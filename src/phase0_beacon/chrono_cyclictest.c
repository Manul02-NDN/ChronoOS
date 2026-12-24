/*
 * ChronoOS Sovereign Userspace — Per-Core Hard-RT Scheduling Jitter Profiler
 * Copyright (c) 2026 ChronoOS Project. Proprietary / Clean-Room C99 (0 GPL/LGPL).
 *
 * Clean-room C99 equivalent of:
 *   cyclictest --mlockall --smp --priority=95 --interval=250 --distance=0 -D 30s
 *
 * Locks all virtual memory pages (mlockall), spawns one worker thread pinned to
 * each online hardware CPU via sched_setaffinity, elevates to SCHED_FIFO (prio 95),
 * and measures wake-up latency of clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)
 * at 250 us intervals across a configurable duration (default 30 seconds).
 */

#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define NS_PER_SEC 1000000000LL
#define NS_PER_US  1000LL

typedef struct {
    int      cpu_id;
    int      prio;
    int64_t  interval_ns;
    int      duration_sec;
    uint64_t samples;
    int64_t  min_ns;
    int64_t  max_ns;
    int64_t  sum_ns;
    int      rt_active;
} worker_ctx_t;

static inline int64_t ts_to_ns(const struct timespec *ts) {
    return (int64_t)ts->tv_sec * NS_PER_SEC + (int64_t)ts->tv_nsec;
}

static inline struct timespec ns_to_ts(int64_t ns) {
    struct timespec ts;
    ts.tv_sec  = (time_t)(ns / NS_PER_SEC);
    ts.tv_nsec = (long)(ns % NS_PER_SEC);
    return ts;
}

static void *jitter_worker(void *arg) {
    worker_ctx_t *ctx = (worker_ctx_t *)arg;

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(ctx->cpu_id, &cpuset);
    pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = ctx->prio;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0) {
        ctx->rt_active = 1;
    }

    struct timespec now_ts;
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    int64_t next_ns = ts_to_ns(&now_ts) + ctx->interval_ns;
    int64_t end_ns  = ts_to_ns(&now_ts) + (int64_t)ctx->duration_sec * NS_PER_SEC;

    ctx->samples = 0;
    ctx->min_ns  = INT64_MAX;
    ctx->max_ns  = 0;
    ctx->sum_ns  = 0;

    while (next_ns < end_ns) {
        struct timespec target_ts = ns_to_ts(next_ns);
        int rc;
        do {
            rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &target_ts, NULL);
        } while (rc == EINTR);

        clock_gettime(CLOCK_MONOTONIC, &now_ts);
        int64_t actual_ns = ts_to_ns(&now_ts);
        int64_t lat_ns    = actual_ns - next_ns;
        if (lat_ns < 0) {
            lat_ns = 0;
        }

        if (lat_ns < ctx->min_ns) ctx->min_ns = lat_ns;
        if (lat_ns > ctx->max_ns) ctx->max_ns = lat_ns;
        ctx->sum_ns += lat_ns;
        ctx->samples++;

        next_ns += ctx->interval_ns;
        if (actual_ns > next_ns) {
            /* Catch up cleanly if a huge SMI/BIOS stall occurred */
            int64_t missed = (actual_ns - next_ns) / ctx->interval_ns + 1;
            next_ns += missed * ctx->interval_ns;
        }
    }

    return NULL;
}

int main(int argc, char **argv) {
    int duration_sec = 30;
    int prio         = 95;
    int interval_us  = 250;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            duration_sec = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            prio = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            interval_us = atoi(argv[++i]);
        }
    }

    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        fprintf(stderr, "[WARN] mlockall failed: %s\n", strerror(errno));
    }

    long ncpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpus < 1) ncpus = 1;
    if (ncpus > 128) ncpus = 128;

    printf("ChronoOS Clean-Room RT Jitter Profiler (TIMER_ABSTIME, interval=%d us, prio=%d, duration=%d s, cpus=%ld)\n",
           interval_us, prio, duration_sec, ncpus);
    fflush(stdout);

    worker_ctx_t *ctxs = (worker_ctx_t *)calloc((size_t)ncpus, sizeof(worker_ctx_t));
    pthread_t    *tids = (pthread_t *)calloc((size_t)ncpus, sizeof(pthread_t));
    if (!ctxs || !tids) {
        fprintf(stderr, "Allocation failure\n");
        return 1;
    }

    for (long c = 0; c < ncpus; c++) {
        ctxs[c].cpu_id       = (int)c;
        ctxs[c].prio         = prio;
        ctxs[c].interval_ns  = (int64_t)interval_us * NS_PER_US;
        ctxs[c].duration_sec = duration_sec;
        pthread_create(&tids[c], NULL, jitter_worker, &ctxs[c]);
    }

    int64_t global_max_ns = 0;
    for (long c = 0; c < ncpus; c++) {
        pthread_join(tids[c], NULL);
        if (ctxs[c].max_ns > global_max_ns) {
            global_max_ns = ctxs[c].max_ns;
        }
    }

    printf("------------------------------------------------------------------------\n");
    printf("CPU   Policy         Samples       Min(us)    Avg(us)    Max(us)\n");
    printf("------------------------------------------------------------------------\n");
    for (long c = 0; c < ncpus; c++) {
        double min_us = ctxs[c].samples ? (double)ctxs[c].min_ns / 1000.0 : 0.0;
        double avg_us = ctxs[c].samples ? ((double)ctxs[c].sum_ns / (double)ctxs[c].samples) / 1000.0 : 0.0;
        double max_us = ctxs[c].samples ? (double)ctxs[c].max_ns / 1000.0 : 0.0;
        printf("T:%-2ld  %-12s %10" PRIu64 "    %8.2f   %8.2f   %8.2f\n",
               c,
               ctxs[c].rt_active ? "SCHED_FIFO" : "SCHED_OTHER",
               ctxs[c].samples,
               min_us,
               avg_us,
               max_us);
    }
    printf("------------------------------------------------------------------------\n");
    printf("WORST_CASE_MAX_JITTER_US: %.2f us\n", (double)global_max_ns / 1000.0);

    free(tids);
    free(ctxs);
    return 0;
}
