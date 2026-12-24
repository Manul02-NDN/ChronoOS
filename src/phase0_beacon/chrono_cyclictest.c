/*
 * ChronoOS Sovereign Userspace — Per-Core Hard-RT Scheduling Jitter Profiler
 * Copyright (c) 2026 ChronoOS Project. Proprietary / Clean-Room C99 (0 GPL/LGPL).
 *
 * Clean-room C99 equivalent of:
 *   cyclictest --mlockall --smp --priority=95 --interval=250 --distance=0 -D 60s
 *
 * Locks all virtual memory pages (mlockall), spawns worker threads pinned to
 * selected (or all online) hardware CPUs via sched_setaffinity, elevates to
 * SCHED_FIFO (prio 95), and records exact Min / Avg / P99 / Max wake-up latency
 * of clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME).
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../../include/chrono/chrono_shm.h"

static ChronoSharedBus *g_shm_bus       = NULL;
static atomic_int       g_workers_ready = 0;
static atomic_int       g_start_gate    = 0;

#define NS_PER_SEC    1000000000LL
#define NS_PER_US     1000LL
#define HIST_BINS_100NS 20000 /* 0.0 us .. 2000.0 us at 0.1 us resolution */

typedef struct {
    int       cpu_id;
    int       prio;
    int64_t   interval_ns;
    int       duration_sec;
    uint64_t  samples;
    int64_t   min_ns;
    int64_t   max_ns;
    int64_t   sum_ns;
    int       rt_active;
    uint32_t *hist;
    uint64_t  hist_overflow;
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

static double compute_p99_us(const worker_ctx_t *ctx) {
    if (ctx->samples == 0) return 0.0;
    uint64_t target = (ctx->samples * 99ULL + 99ULL) / 100ULL;
    uint64_t acc = 0;
    for (int b = 0; b < HIST_BINS_100NS; b++) {
        acc += ctx->hist[b];
        if (acc >= target) {
            return (double)b * 0.1;
        }
    }
    return (double)ctx->max_ns / 1000.0;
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

    /* Pre-touch histogram pages while mlocked, then synchronize at startup barrier
     * so main()'s pthread_create/mprotect guard-page TLB shootdowns finish before t=0 */
    memset(ctx->hist, 0, HIST_BINS_100NS * sizeof(uint32_t));
    atomic_fetch_add_explicit(&g_workers_ready, 1, memory_order_release);
    while (atomic_load_explicit(&g_start_gate, memory_order_acquire) == 0) {
        sched_yield();
    }

    struct timespec now_ts;
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    int64_t next_ns = ts_to_ns(&now_ts) + ctx->interval_ns;
    int64_t end_ns  = ts_to_ns(&now_ts) + (int64_t)ctx->duration_sec * NS_PER_SEC;

    ctx->samples       = 0;
    ctx->min_ns        = INT64_MAX;
    ctx->max_ns        = 0;
    ctx->sum_ns        = 0;
    ctx->hist_overflow = 0;

    while (next_ns < end_ns) {
        struct timespec target_ts = ns_to_ts(next_ns);
        int rc;
        do {
            rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &target_ts, NULL);
        } while (rc == EINTR);

        clock_gettime(CLOCK_MONOTONIC, &now_ts);
        int64_t actual_ns = ts_to_ns(&now_ts);
        int64_t lat_ns    = actual_ns - next_ns;
        if (lat_ns < 0) lat_ns = 0;

        if (lat_ns < ctx->min_ns) ctx->min_ns = lat_ns;
        if (lat_ns > ctx->max_ns) ctx->max_ns = lat_ns;
        ctx->sum_ns += lat_ns;
        ctx->samples++;

        int64_t bin = lat_ns / 100LL;
        if (bin < HIST_BINS_100NS) {
            ctx->hist[bin]++;
        } else {
            ctx->hist_overflow++;
        }

        /* Wait-free O(1) atomic publish to /dev/shm/chrono_bus_v1 every 4096 wakeups (~1s).
         * CRITICAL HARD-RT RULE: NEVER scan the 80 KiB histogram inside the RT loop because
         * 80 KiB > Haswell-EP 32 KiB L1D cache and would evict 100% of L1D! */
        if (g_shm_bus && ctx->cpu_id >= 0 && ctx->cpu_id < CHRONO_MAX_CORES &&
            ((ctx->samples & 4095ULL) == 0ULL)) {
            ChronoRtJitterCell *jc = &g_shm_bus->rt_jitter[ctx->cpu_id];
            uint32_t avg_ns = (uint32_t)(ctx->sum_ns / (int64_t)ctx->samples);
            atomic_store_explicit(&jc->min_ns, (uint32_t)ctx->min_ns, memory_order_relaxed);
            atomic_store_explicit(&jc->avg_ns, avg_ns, memory_order_relaxed);
            atomic_store_explicit(&jc->max_ns, (uint32_t)ctx->max_ns, memory_order_relaxed);
            atomic_store_explicit(&jc->samples, ctx->samples, memory_order_relaxed);
            atomic_store_explicit(&jc->updated_mono_ns, (uint64_t)actual_ns, memory_order_release);
        }

        next_ns += ctx->interval_ns;
        if (actual_ns > next_ns) {
            int64_t missed = (actual_ns - next_ns) / ctx->interval_ns + 1;
            next_ns += missed * ctx->interval_ns;
        }
    }

    return NULL;
}

static int parse_cpulist(const char *spec, int *out_cpus, int max_cpus) {
    int count = 0;
    const char *p = spec;
    while (*p && count < max_cpus) {
        char *endp = NULL;
        long a = strtol(p, &endp, 10);
        if (endp == p) break;
        p = endp;
        long b = a;
        if (*p == '-') {
            p++;
            b = strtol(p, &endp, 10);
            p = endp;
        }
        for (long c = a; c <= b && count < max_cpus; c++) {
            out_cpus[count++] = (int)c;
        }
        if (*p == ',') p++;
    }
    return count;
}

int main(int argc, char **argv) {
    int duration_sec      = 30;
    int prio              = 95;
    int interval_us       = 250;
    const char *cpu_spec  = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            duration_sec = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            prio = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            interval_us = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            cpu_spec = argv[++i];
        }
    }

    /* Optionally attach to live ChronoOS SHM IPC bus before mlockall */
    {
        int sfd = open(CHRONO_SHM_FS_PATH, O_RDWR | O_CLOEXEC);
        if (sfd >= 0) {
            struct stat st;
            if (fstat(sfd, &st) == 0 && (size_t)st.st_size >= sizeof(ChronoSharedBus)) {
                void *mp = mmap(NULL, sizeof(ChronoSharedBus), PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
                if (mp != MAP_FAILED) {
                    ChronoSharedBus *cand = (ChronoSharedBus *)mp;
                    if (cand->magic == CHRONO_SHM_MAGIC) {
                        g_shm_bus = cand;
                    } else {
                        munmap(mp, sizeof(ChronoSharedBus));
                    }
                }
            }
            close(sfd);
        }
    }

    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        fprintf(stderr, "[WARN] mlockall failed: %s\n", strerror(errno));
    }

    int cpu_list[128];
    int nworkers = 0;
    if (cpu_spec) {
        nworkers = parse_cpulist(cpu_spec, cpu_list, 128);
    } else {
        long ncpus = sysconf(_SC_NPROCESSORS_ONLN);
        if (ncpus < 1) ncpus = 1;
        if (ncpus > 128) ncpus = 128;
        for (long c = 0; c < ncpus; c++) {
            cpu_list[nworkers++] = (int)c;
        }
    }

    printf("ChronoOS Clean-Room RT Jitter Profiler (TIMER_ABSTIME, interval=%d us, prio=%d, duration=%d s, threads=%d)\n",
           interval_us, prio, duration_sec, nworkers);
    fflush(stdout);

    worker_ctx_t *ctxs = (worker_ctx_t *)calloc((size_t)nworkers, sizeof(worker_ctx_t));
    pthread_t    *tids = (pthread_t *)calloc((size_t)nworkers, sizeof(pthread_t));
    if (!ctxs || !tids) {
        fprintf(stderr, "Allocation failure\n");
        return 1;
    }

    for (int i = 0; i < nworkers; i++) {
        ctxs[i].cpu_id       = cpu_list[i];
        ctxs[i].prio         = prio;
        ctxs[i].interval_ns  = (int64_t)interval_us * NS_PER_US;
        ctxs[i].duration_sec = duration_sec;
        ctxs[i].hist         = (uint32_t *)calloc(HIST_BINS_100NS, sizeof(uint32_t));
        if (!ctxs[i].hist) {
            fprintf(stderr, "Histogram allocation failure\n");
            return 1;
        }
        pthread_create(&tids[i], NULL, jitter_worker, &ctxs[i]);
    }

    while (atomic_load_explicit(&g_workers_ready, memory_order_acquire) < nworkers) {
        usleep(1000);
    }
    usleep(2000);
    atomic_store_explicit(&g_start_gate, 1, memory_order_release);

    int64_t global_max_ns = 0;
    double  global_max_p99 = 0.0;
    for (int i = 0; i < nworkers; i++) {
        pthread_join(tids[i], NULL);
        if (ctxs[i].max_ns > global_max_ns) {
            global_max_ns = ctxs[i].max_ns;
        }
    }

    printf("-----------------------------------------------------------------------------------\n");
    printf("CPU    Policy         Samples       Min(us)    Avg(us)    P99(us)    Max(us)\n");
    printf("-----------------------------------------------------------------------------------\n");
    for (int i = 0; i < nworkers; i++) {
        double min_us = ctxs[i].samples ? (double)ctxs[i].min_ns / 1000.0 : 0.0;
        double avg_us = ctxs[i].samples ? ((double)ctxs[i].sum_ns / (double)ctxs[i].samples) / 1000.0 : 0.0;
        double p99_us = compute_p99_us(&ctxs[i]);
        double max_us = ctxs[i].samples ? (double)ctxs[i].max_ns / 1000.0 : 0.0;
        if (p99_us > global_max_p99) global_max_p99 = p99_us;
        printf("CPU%-2d  %-12s %10" PRIu64 "    %8.2f   %8.2f   %8.2f   %8.2f\n",
               ctxs[i].cpu_id,
               ctxs[i].rt_active ? "SCHED_FIFO" : "SCHED_OTHER",
               ctxs[i].samples,
               min_us,
               avg_us,
               p99_us,
               max_us);
        if (g_shm_bus && ctxs[i].cpu_id >= 0 && ctxs[i].cpu_id < CHRONO_MAX_CORES && ctxs[i].samples > 0) {
            struct timespec ets;
            clock_gettime(CLOCK_MONOTONIC, &ets);
            ChronoRtJitterCell *jc = &g_shm_bus->rt_jitter[ctxs[i].cpu_id];
            atomic_store_explicit(&jc->min_ns, (uint32_t)ctxs[i].min_ns, memory_order_relaxed);
            atomic_store_explicit(&jc->avg_ns, (uint32_t)(avg_us * 1000.0), memory_order_relaxed);
            atomic_store_explicit(&jc->p99_ns, (uint32_t)(p99_us * 1000.0), memory_order_relaxed);
            atomic_store_explicit(&jc->max_ns, (uint32_t)ctxs[i].max_ns, memory_order_relaxed);
            atomic_store_explicit(&jc->samples, ctxs[i].samples, memory_order_relaxed);
            atomic_store_explicit(&jc->updated_mono_ns, (uint64_t)ts_to_ns(&ets), memory_order_release);
        }
        free(ctxs[i].hist);
    }
    printf("-----------------------------------------------------------------------------------\n");
    printf("WORST_CASE_P99_JITTER_US: %.2f us | WORST_CASE_MAX_JITTER_US: %.2f us\n",
           global_max_p99, (double)global_max_ns / 1000.0);

    free(tids);
    free(ctxs);
    return 0;
}
