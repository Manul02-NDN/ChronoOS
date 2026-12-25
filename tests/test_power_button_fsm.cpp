/*
 * Unit test for ChronoOS PowerButtonFsm (include/chrono/power_button_fsm.h)
 * Verifies all 7 required gesture transitions & edge cases.
 */
#include "chrono/power_button_fsm.h"

#include <cstdio>

static int g_fail = 0;

static void check(bool ok, const char *name) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++g_fail;
}

int main() {
    ChronoPwrBtnFsm fsm;

    /* 1. Debounce glitch (< 30 ms) -> IDLE */
    chrono_pwrbtn_fsm_init(&fsm);
    check(chrono_pwrbtn_fsm_on_press(&fsm, 100) == CHRONO_PWRBTN_ACTION_NONE, "glitch press");
    check(chrono_pwrbtn_fsm_on_release(&fsm, 115) == CHRONO_PWRBTN_ACTION_NONE, "glitch release (15 ms)");
    check(fsm.click_count == 0u, "glitch ignored (click_count == 0)");
    check(chrono_pwrbtn_fsm_on_tick(&fsm, 1000) == CHRONO_PWRBTN_ACTION_NONE, "glitch tick -> IDLE");

    /* 2. 1 short click -> IDLE after 750 ms */
    chrono_pwrbtn_fsm_init(&fsm);
    chrono_pwrbtn_fsm_on_press(&fsm, 1000);
    chrono_pwrbtn_fsm_on_release(&fsm, 1120);
    check(fsm.click_count == 1u, "1 click recorded");
    check(chrono_pwrbtn_fsm_on_tick(&fsm, 1900) == CHRONO_PWRBTN_ACTION_NONE && fsm.click_count == 0u,
          "1 click -> IDLE after 750 ms");

    /* 3. 2 short clicks -> SAFE_SHUTDOWN */
    chrono_pwrbtn_fsm_init(&fsm);
    chrono_pwrbtn_fsm_on_press(&fsm, 2000);
    chrono_pwrbtn_fsm_on_release(&fsm, 2100);
    chrono_pwrbtn_fsm_on_press(&fsm, 2300);
    chrono_pwrbtn_fsm_on_release(&fsm, 2400);
    check(chrono_pwrbtn_fsm_on_tick(&fsm, 3000) == CHRONO_PWRBTN_ACTION_NONE, "2 clicks waiting inside 750 ms gap");
    check(chrono_pwrbtn_fsm_on_tick(&fsm, 3200) == CHRONO_PWRBTN_ACTION_SAFE_SHUTDOWN,
          "2 clicks -> ACTION_SAFE_SHUTDOWN");

    /* 4. 3 short clicks -> SMART_UPDATE */
    chrono_pwrbtn_fsm_init(&fsm);
    for (uint64_t i = 0; i < 3; ++i) {
        chrono_pwrbtn_fsm_on_press(&fsm, 4000 + i * 250);
        chrono_pwrbtn_fsm_on_release(&fsm, 4100 + i * 250);
    }
    check(chrono_pwrbtn_fsm_on_tick(&fsm, 5400) == CHRONO_PWRBTN_ACTION_SMART_UPDATE,
          "3 clicks -> ACTION_SMART_UPDATE");

    /* 5. 4 short clicks without 5th -> IDLE */
    chrono_pwrbtn_fsm_init(&fsm);
    for (uint64_t i = 0; i < 4; ++i) {
        chrono_pwrbtn_fsm_on_press(&fsm, 6000 + i * 250);
        chrono_pwrbtn_fsm_on_release(&fsm, 6100 + i * 250);
    }
    check(chrono_pwrbtn_fsm_on_tick(&fsm, 7800) == CHRONO_PWRBTN_ACTION_NONE && fsm.click_count == 0u,
          "4 clicks without 5th -> IDLE");

    /* 6. 4 short clicks + 5th held 500 ms (< 1000 ms) -> IDLE */
    chrono_pwrbtn_fsm_init(&fsm);
    for (uint64_t i = 0; i < 4; ++i) {
        chrono_pwrbtn_fsm_on_press(&fsm, 8000 + i * 250);
        chrono_pwrbtn_fsm_on_release(&fsm, 8100 + i * 250);
    }
    chrono_pwrbtn_fsm_on_press(&fsm, 9100);
    check(chrono_pwrbtn_fsm_on_tick(&fsm, 9550) == CHRONO_PWRBTN_ACTION_NONE, "5th click at 450 ms -> not yet");
    check(chrono_pwrbtn_fsm_on_release(&fsm, 9600) == CHRONO_PWRBTN_ACTION_NONE && fsm.click_count == 0u,
          "4 clicks + 5th 500 ms -> IDLE");

    /* 7. 4 short clicks + 5th held 1050 ms (>= 1000 ms) -> FACTORY_RESET */
    chrono_pwrbtn_fsm_init(&fsm);
    for (uint64_t i = 0; i < 4; ++i) {
        chrono_pwrbtn_fsm_on_press(&fsm, 10000 + i * 250);
        chrono_pwrbtn_fsm_on_release(&fsm, 10100 + i * 250);
    }
    chrono_pwrbtn_fsm_on_press(&fsm, 11100);
    check(chrono_pwrbtn_fsm_on_tick(&fsm, 12050) == CHRONO_PWRBTN_ACTION_NONE, "5th click at 950 ms -> not yet");
    check(chrono_pwrbtn_fsm_on_tick(&fsm, 12150) == CHRONO_PWRBTN_ACTION_FACTORY_RESET,
          "4 clicks + 5th 1050 ms -> ACTION_FACTORY_RESET");
    check(chrono_pwrbtn_fsm_on_release(&fsm, 12200) == CHRONO_PWRBTN_ACTION_NONE,
          "subsequent release after hold_fired -> NONE (no double trigger)");

    std::printf("POWER_BUTTON_FSM_TEST failures=%d\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
