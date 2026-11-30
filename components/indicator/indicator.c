/* indicator: docs/fsm.md LED table + overlays (TASKS.md T12 step 3, ADR-006).
 * Hardware-free plain C11. Every blink is "where are we inside the period", computed from now_ms
 * and a phase origin; nothing toggles, so a missed or doubled call cannot shift a pattern. */
#include "indicator.h"

#include <stddef.h>

/* ON first: true for the first on_ms of every period that starts at t0. Unsigned subtraction
 * gives the right age even after now_ms wraps past 2^32 (≈ 49.7 days). */
static bool blink(uint32_t now_ms, uint32_t t0_ms, uint32_t period_ms, uint32_t on_ms)
{
    return ((now_ms - t0_ms) % period_ms) < on_ms;
}

void indicator_init(indicator_t *ind, const indicator_cfg_t *cfg)
{
    ind->cfg = *cfg;
    ind->green_t0_ms = 0;
    ind->last_state = FSM_ST_SLEEP;
    ind->state_t0_ms = 0;
    ind->reset_flashes = 0;
    ind->reset_t0_ms = 0;
}

void indicator_note_press(indicator_t *ind, uint32_t now_ms)
{
    ind->green_t0_ms = now_ms;
}

void indicator_start_reset_code(indicator_t *ind, uint8_t flashes, uint32_t now_ms)
{
    ind->reset_flashes = flashes;
    ind->reset_t0_ms = now_ms;
}

/* Reset-code overlay. Returns false when no code is running (red is then the state's).
 * Flash k (0-based) is on during [k*500, k*500+200); after the last one red stays off for the
 * pause, then the code is finished and cleared. */
static bool reset_code_red(indicator_t *ind, uint32_t now_ms, bool *red)
{
    if (ind->reset_flashes == 0) {
        return false;
    }
    const uint32_t slot = INDICATOR_CODE_ON_MS + INDICATOR_CODE_OFF_MS;
    uint32_t age = now_ms - ind->reset_t0_ms;
    uint32_t total = (uint32_t)ind->reset_flashes * slot + INDICATOR_CODE_PAUSE_MS;
    if (age >= total) {
        ind->reset_flashes = 0; /* shown once */
        return false;
    }
    *red = (age < (uint32_t)ind->reset_flashes * slot) && ((age % slot) < INDICATOR_CODE_ON_MS);
    return true;
}

indicator_leds_t indicator_update(indicator_t *ind, fsm_state_t state, uint32_t now_ms, uint8_t load_duty,
                                  indicator_overlay_t overlay)
{
    indicator_leds_t leds = {.green = false, .yellow = false, .red = false, .blue_duty = 0};

    if (state != ind->last_state) {
        ind->last_state = state;
        ind->state_t0_ms = now_ms; /* entry: the red alarm blink starts ON now */
    }

    if (state == FSM_ST_SLEEP || (unsigned)state >= FSM_STATE_COUNT) {
        return leds; /* everything off, no overlays */
    }

    /* Layer 1: the state pattern (docs/fsm.md LED table). */
    if (state == FSM_ST_STANDBY) {
        leds.green = blink(now_ms, ind->green_t0_ms, INDICATOR_GREEN_STANDBY_PERIOD_MS, INDICATOR_GREEN_STANDBY_ON_MS);
    } else {
        leds.green = blink(now_ms, ind->green_t0_ms, INDICATOR_GREEN_ACTIVE_PERIOD_MS, INDICATOR_GREEN_ACTIVE_ON_MS);
    }
    leds.yellow = (state == FSM_ST_WARNING);
    if (state == FSM_ST_ALARM) {
        leds.red = blink(now_ms, ind->state_t0_ms, INDICATOR_RED_ALARM_PERIOD_MS, INDICATOR_RED_ALARM_ON_MS);
    } else {
        leds.red = (state == FSM_ST_ALARM_ACK);
    }
    /* T15 (learner's decision 2026-11-30, deviation from §5): blue is off in STANDBY. LEDC stops its PWM
     * during light sleep, so it could only flicker in the ~5 % awake time; keeping LEDC alive would keep a
     * fast clock running in every sleep. Any vibration that matters leaves STANDBY within 300 ms. */
    leds.blue_duty = (state == FSM_ST_STANDBY) ? 0U : load_duty;

    /* Layer 2: overlays replace only their own LEDs. The chord comes last, so it wins over the
     * reset code: it is what the operator is doing right now. */
    bool code_red = false;
    if (reset_code_red(ind, now_ms, &code_red)) {
        leds.red = code_red;
    }
    if (overlay.chord_held_ms >= ind->cfg.crash_ms) {
        leds.yellow = false;
        leds.red = true; /* release now = crash */
    } else if (overlay.chord_held_ms >= ind->cfg.hang_ms) {
        leds.yellow = true;
        leds.red = false; /* release now = hang */
    }
    return leds;
}
