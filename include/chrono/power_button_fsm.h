/*
 * ChronoOS Power Button Gesture Finite-State Machine (PowerButtonFsm)
 * Copyright (c) 2026 ChronoOS Contributors. Licensed under the MIT License.
 *
 * Gesture Map (runs on Service Core CPU 0, 0 heap allocations, pure C99/C++20):
 *   - Glitch (< 30 ms)                         -> IGNORED
 *   - 1 short click (30..650 ms)               -> IGNORED (IDLE after 750 ms gap)
 *   - 2 short clicks (gap <= 750 ms)           -> CHRONO_PWRBTN_ACTION_SAFE_SHUTDOWN
 *   - 3 short clicks (gap <= 750 ms)           -> CHRONO_PWRBTN_ACTION_SMART_UPDATE (USB .ota/.iso -> GitHub)
 *   - 4 short clicks (no 5th or 5th < 1000 ms) -> IGNORED (IDLE)
 *   - 4 short clicks + 5th held >= 1000 ms     -> CHRONO_PWRBTN_ACTION_FACTORY_RESET
 */
#ifndef CHRONO_POWER_BUTTON_FSM_H
#define CHRONO_POWER_BUTTON_FSM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CHRONO_PWRBTN_DEBOUNCE_MS        30ULL
#define CHRONO_PWRBTN_SHORT_MAX_MS       650ULL
#define CHRONO_PWRBTN_MULTI_CLICK_GAP_MS 750ULL
#define CHRONO_PWRBTN_FACTORY_HOLD_MS    1000ULL

typedef enum ChronoPwrBtnAction {
    CHRONO_PWRBTN_ACTION_NONE          = 0,
    CHRONO_PWRBTN_ACTION_SAFE_SHUTDOWN = 1,
    CHRONO_PWRBTN_ACTION_SMART_UPDATE  = 2,
    CHRONO_PWRBTN_ACTION_FACTORY_RESET = 3
} ChronoPwrBtnAction;

typedef struct ChronoPwrBtnFsm {
    uint32_t click_count;
    uint8_t  is_down;
    uint8_t  awaiting_5th_hold;
    uint8_t  hold_fired;
    uint8_t  reserved;
    uint64_t down_ms;
    uint64_t last_up_ms;
    uint64_t last_dur_ms;
} ChronoPwrBtnFsm;

static inline void chrono_pwrbtn_fsm_init(ChronoPwrBtnFsm *f) {
    if (!f) return;
    f->click_count       = 0u;
    f->is_down           = 0u;
    f->awaiting_5th_hold = 0u;
    f->hold_fired        = 0u;
    f->reserved          = 0u;
    f->down_ms           = 0ULL;
    f->last_up_ms        = 0ULL;
    f->last_dur_ms       = 0ULL;
}

static inline void chrono_pwrbtn_fsm_reset(ChronoPwrBtnFsm *f) {
    if (!f) return;
    f->click_count       = 0u;
    f->is_down           = 0u;
    f->awaiting_5th_hold = 0u;
    f->hold_fired        = 0u;
    f->down_ms           = 0ULL;
    f->last_up_ms        = 0ULL;
}

static inline ChronoPwrBtnAction chrono_pwrbtn_fsm_on_press(ChronoPwrBtnFsm *f, uint64_t now_ms) {
    if (!f || f->is_down) return CHRONO_PWRBTN_ACTION_NONE;
    /* If previous sequence expired before this press, flush it first */
    if (f->click_count > 0u && now_ms >= f->last_up_ms &&
        (now_ms - f->last_up_ms) >= CHRONO_PWRBTN_MULTI_CLICK_GAP_MS) {
        uint32_t prev = f->click_count;
        chrono_pwrbtn_fsm_reset(f);
        f->is_down = 1u;
        f->down_ms = now_ms;
        if (prev == 2u) return CHRONO_PWRBTN_ACTION_SAFE_SHUTDOWN;
        if (prev == 3u) return CHRONO_PWRBTN_ACTION_SMART_UPDATE;
        return CHRONO_PWRBTN_ACTION_NONE;
    }
    f->is_down = 1u;
    f->down_ms = now_ms;
    if (f->click_count == 4u) {
        f->awaiting_5th_hold = 1u;
        f->hold_fired        = 0u;
    }
    return CHRONO_PWRBTN_ACTION_NONE;
}

static inline ChronoPwrBtnAction chrono_pwrbtn_fsm_on_release(ChronoPwrBtnFsm *f, uint64_t now_ms) {
    if (!f || !f->is_down) return CHRONO_PWRBTN_ACTION_NONE;
    f->is_down = 0u;
    uint64_t dur = (now_ms >= f->down_ms) ? (now_ms - f->down_ms) : 0ULL;
    f->last_dur_ms = dur;

    if (f->hold_fired) {
        chrono_pwrbtn_fsm_reset(f);
        return CHRONO_PWRBTN_ACTION_NONE;
    }

    if (f->awaiting_5th_hold) {
        chrono_pwrbtn_fsm_reset(f);
        if (dur >= CHRONO_PWRBTN_FACTORY_HOLD_MS) {
            return CHRONO_PWRBTN_ACTION_FACTORY_RESET;
        }
        return CHRONO_PWRBTN_ACTION_NONE;
    }

    /* Debounce glitch (< 30 ms) */
    if (dur < CHRONO_PWRBTN_DEBOUNCE_MS) {
        return CHRONO_PWRBTN_ACTION_NONE;
    }

    /* Normal short click (30..650 ms) */
    if (dur <= CHRONO_PWRBTN_SHORT_MAX_MS) {
        if (f->click_count < 4u) {
            f->click_count++;
            f->last_up_ms = now_ms;
        } else {
            chrono_pwrbtn_fsm_reset(f);
        }
        return CHRONO_PWRBTN_ACTION_NONE;
    }

    /* Overlong press on clicks 1..4 -> cancel sequence safely */
    chrono_pwrbtn_fsm_reset(f);
    return CHRONO_PWRBTN_ACTION_NONE;
}

static inline ChronoPwrBtnAction chrono_pwrbtn_fsm_on_tick(ChronoPwrBtnFsm *f, uint64_t now_ms) {
    if (!f) return CHRONO_PWRBTN_ACTION_NONE;

    /* Live 5th-click hold completion at >= 1000 ms */
    if (f->is_down && f->awaiting_5th_hold && !f->hold_fired &&
        now_ms >= f->down_ms && (now_ms - f->down_ms) >= CHRONO_PWRBTN_FACTORY_HOLD_MS) {
        f->hold_fired = 1u;
        f->last_dur_ms = now_ms - f->down_ms;
        return CHRONO_PWRBTN_ACTION_FACTORY_RESET;
    }

    /* Multi-click gap expiration when released */
    if (!f->is_down && f->click_count > 0u &&
        now_ms >= f->last_up_ms && (now_ms - f->last_up_ms) >= CHRONO_PWRBTN_MULTI_CLICK_GAP_MS) {
        uint32_t cnt = f->click_count;
        chrono_pwrbtn_fsm_reset(f);
        if (cnt == 2u) return CHRONO_PWRBTN_ACTION_SAFE_SHUTDOWN;
        if (cnt == 3u) return CHRONO_PWRBTN_ACTION_SMART_UPDATE;
        /* cnt == 1 or cnt == 4 (without 5th hold) -> IDLE */
        return CHRONO_PWRBTN_ACTION_NONE;
    }

    return CHRONO_PWRBTN_ACTION_NONE;
}

static inline const char *chrono_pwrbtn_action_name(ChronoPwrBtnAction a) {
    switch (a) {
    case CHRONO_PWRBTN_ACTION_SAFE_SHUTDOWN: return "SAFE_SHUTDOWN";
    case CHRONO_PWRBTN_ACTION_SMART_UPDATE:  return "SMART_UPDATE";
    case CHRONO_PWRBTN_ACTION_FACTORY_RESET: return "FACTORY_RESET";
    case CHRONO_PWRBTN_ACTION_NONE:
    default:                                 return "NONE";
    }
}

#ifdef __cplusplus
}
#endif

#endif /* CHRONO_POWER_BUTTON_FSM_H */
