/*
 * ChronoOS Power Button Hybrid HAL (evdev + Super I/O PSIN# fallback for x86 ACPI boards)
 * Copyright (c) 2026 ChronoOS Contributors. Licensed under the MIT License.
 *
 * Scans /dev/input/event* for KEY_POWER (116) capable devices (including ACPI PNP0C0C,
 * LNXPWRBN, and /dev/uinput test devices), reads EV_KEY events non-blockingly on CPU 0,
 * and falls back to Super I/O NCT677x/NCT679x / IT87xx PSIN# polling if an x86 board
 * delivers an instant (< 40 ms) ACPI pulse on the 5th press.
 */
#ifndef CHRONO_POWER_BUTTON_HAL_H
#define CHRONO_POWER_BUTTON_HAL_H

#include "chrono/power_button_fsm.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#if defined(__x86_64__) || defined(__i386__)
#include <sys/io.h>
#endif

#define CHRONO_PWRBTN_MAX_FDS 16

typedef struct ChronoPwrBtnHal {
    int            fds[CHRONO_PWRBTN_MAX_FDS];
    char           paths[CHRONO_PWRBTN_MAX_FDS][64];
    int            fd_count;
    uint64_t       last_scan_ms;
    ChronoPwrBtnFsm fsm;
} ChronoPwrBtnHal;

static inline uint64_t chrono_pwrbtn_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static inline int chrono_pwrbtn_has_key_power(int fd) {
    unsigned char ev_bits[(EV_MAX + 7) / 8];
    unsigned char key_bits[(KEY_MAX + 7) / 8];
    memset(ev_bits, 0, sizeof(ev_bits));
    memset(key_bits, 0, sizeof(key_bits));
    if (ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) < 0) return 0;
    if (!(ev_bits[EV_KEY / 8] & (1u << (EV_KEY % 8)))) return 0;
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) < 0) return 0;
    return (key_bits[KEY_POWER / 8] & (1u << (KEY_POWER % 8))) != 0;
}

static inline void chrono_pwrbtn_hal_close(ChronoPwrBtnHal *h) {
    if (!h) return;
    for (int i = 0; i < h->fd_count; i++) {
        if (h->fds[i] >= 0) close(h->fds[i]);
        h->fds[i] = -1;
        h->paths[i][0] = '\0';
    }
    h->fd_count = 0;
}

static inline int chrono_pwrbtn_hal_scan(ChronoPwrBtnHal *h, uint64_t now_ms) {
    if (!h) return 0;
    h->last_scan_ms = now_ms;
    DIR *d = opendir("/dev/input");
    if (!d) return h->fd_count;

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        if (h->fd_count >= CHRONO_PWRBTN_MAX_FDS) break;
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/%.48s", de->d_name);

        int already = 0;
        for (int i = 0; i < h->fd_count; i++) {
            if (strcmp(h->paths[i], path) == 0) { already = 1; break; }
        }
        if (already) continue;

        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (chrono_pwrbtn_has_key_power(fd)) {
            h->fds[h->fd_count] = fd;
            snprintf(h->paths[h->fd_count], sizeof(h->paths[h->fd_count]), "%s", path);
            h->fd_count++;
        } else {
            close(fd);
        }
    }
    closedir(d);
    return h->fd_count;
}

static inline void chrono_pwrbtn_hal_init(ChronoPwrBtnHal *h) {
    if (!h) return;
    memset(h, 0, sizeof(*h));
    for (int i = 0; i < CHRONO_PWRBTN_MAX_FDS; i++) h->fds[i] = -1;
    chrono_pwrbtn_fsm_init(&h->fsm);
    chrono_pwrbtn_hal_scan(h, chrono_pwrbtn_now_ms());
}

/*
 * Super I/O PSIN# live pin check (Nuvoton NCT677x/NCT679x on X99 / IT87xx fallback).
 * Returns 1 if physical power button pin PSIN# is currently asserted (low), 0 otherwise.
 */
static inline int chrono_pwrbtn_sio_psin_held(void) {
#if defined(__x86_64__) || defined(__i386__)
    if (iopl(3) != 0) return 0;
    /* Enter Nuvoton NCT677x/NCT679x extended function mode on 0x2E */
    outb(0x87, 0x2E);
    outb(0x87, 0x2E);
    outb(0x20, 0x2E);
    unsigned char id_hi = inb(0x2F);
    int held = 0;
    if (id_hi == 0xC8 || id_hi == 0xC9 || id_hi == 0xD1 || id_hi == 0xD4 || id_hi == 0xC5) {
        /* Select LDN 0x0A (ACPI), read CR E6 bit 4 (PSIN# status: active-low) */
        outb(0x07, 0x2E);
        outb(0x0A, 0x2F);
        outb(0xE6, 0x2E);
        unsigned char st = inb(0x2F);
        held = ((st & 0x10u) == 0u) ? 1 : 0;
    }
    /* Exit extended function mode */
    outb(0xAA, 0x2E);
    return held;
#else
    return 0;
#endif
}

static inline ChronoPwrBtnAction chrono_pwrbtn_hal_poll(ChronoPwrBtnHal *h) {
    if (!h) return CHRONO_PWRBTN_ACTION_NONE;
    uint64_t now = chrono_pwrbtn_now_ms();

    /* Periodically scan /dev/input for newly created devices (e.g. /dev/uinput) */
    if (now >= h->last_scan_ms && (now - h->last_scan_ms) >= 1000ULL) {
        chrono_pwrbtn_hal_scan(h, now);
    }

    ChronoPwrBtnAction act = CHRONO_PWRBTN_ACTION_NONE;
    for (int i = 0; i < h->fd_count; i++) {
        if (h->fds[i] < 0) continue;
        struct input_event ev;
        for (;;) {
            ssize_t n = read(h->fds[i], &ev, sizeof(ev));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                /* Device removed (e.g. uinput closed) */
                close(h->fds[i]);
                for (int j = i; j + 1 < h->fd_count; j++) {
                    h->fds[j] = h->fds[j + 1];
                    memcpy(h->paths[j], h->paths[j + 1], sizeof(h->paths[j]));
                }
                h->fd_count--;
                h->fds[h->fd_count] = -1;
                i--;
                break;
            }
            if ((size_t)n != sizeof(ev)) break;
            if (ev.type != EV_KEY || ev.code != KEY_POWER) continue;
            now = chrono_pwrbtn_now_ms();
            if (ev.value == 1) {
                ChronoPwrBtnAction a = chrono_pwrbtn_fsm_on_press(&h->fsm, now);
                if (a != CHRONO_PWRBTN_ACTION_NONE) act = a;
            } else if (ev.value == 0) {
                /* Hybrid Super I/O PSIN# fallback: if 5th click got an instant (<40 ms) ACPI release,
                 * poll physical PSIN# every 20 ms up to 1000 ms to detect true 1-second physical hold */
                if (h->fsm.awaiting_5th_hold && now >= h->fsm.down_ms && (now - h->fsm.down_ms) < 40ULL) {
                    if (chrono_pwrbtn_sio_psin_held()) {
                        uint64_t start = h->fsm.down_ms;
                        while (chrono_pwrbtn_sio_psin_held()) {
                            usleep(20000);
                            now = chrono_pwrbtn_now_ms();
                            if ((now - start) >= CHRONO_PWRBTN_FACTORY_HOLD_MS) break;
                        }
                    }
                }
                ChronoPwrBtnAction a = chrono_pwrbtn_fsm_on_release(&h->fsm, now);
                if (a != CHRONO_PWRBTN_ACTION_NONE) act = a;
            }
        }
    }

    if (act == CHRONO_PWRBTN_ACTION_NONE) {
        act = chrono_pwrbtn_fsm_on_tick(&h->fsm, chrono_pwrbtn_now_ms());
    }
    return act;
}

#endif /* CHRONO_POWER_BUTTON_HAL_H */
