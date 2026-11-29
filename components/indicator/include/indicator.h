#pragma once

/* indicator: FSM state + time → the four LED levels of docs/fsm.md "LED table" (TASKS.md T11/T12, §5).
 * Hardware-free plain C11 (ADR-006): it returns levels, the control task writes them through board_hal.
 * Blinking is computed from now_ms (phase = (now_ms - t0) % period), so the result depends only on
 * the inputs and the few timestamps kept in indicator_t. The caller owns the state (no malloc). */

#include <stdbool.h>
#include <stdint.h>

#include "monitor_fsm.h"

typedef struct {
    bool green;
    bool yellow;
    bool red;
    uint8_t blue_duty; /* LEDC duty, 0..255 (8-bit timer, app_config.h) */
} indicator_leds_t;

typedef struct {
    uint32_t hang_ms;  /* chord feedback: yellow from here (3000) */
    uint32_t crash_ms; /* chord feedback: red instead of yellow from here (6000) */
} indicator_cfg_t;

/* Pattern timings, docs/fsm.md LED table and ADR-003 / T14 (flash code). */
#define INDICATOR_GREEN_ACTIVE_PERIOD_MS 1000U
#define INDICATOR_GREEN_ACTIVE_ON_MS 500U
#define INDICATOR_GREEN_STANDBY_PERIOD_MS 2000U
#define INDICATOR_GREEN_STANDBY_ON_MS 100U
#define INDICATOR_RED_ALARM_PERIOD_MS 200U
#define INDICATOR_RED_ALARM_ON_MS 100U
#define INDICATOR_CODE_ON_MS 200U
#define INDICATOR_CODE_OFF_MS 300U
#define INDICATOR_CODE_PAUSE_MS 1000U

typedef struct {
    indicator_cfg_t cfg;
    uint32_t green_t0_ms;   /* phase origin of the green blink; moved by a press (feedback) */
    fsm_state_t last_state; /* state seen by the previous indicator_update() */
    uint32_t state_t0_ms;   /* when last_state was entered: phase origin of the red alarm blink */
    uint8_t reset_flashes;  /* reset-code overlay: flashes to show, 0 = none / finished */
    uint32_t reset_t0_ms;   /* start of the reset-code sequence */
} indicator_t;

/* Overlay inputs that are not FSM states (docs/fsm.md "Overlays"). */
typedef struct {
    uint32_t chord_held_ms; /* button_decoder_chord_held_ms(); 0 = no chord */
} indicator_overlay_t;

/* No reset code, green phase origin at 0, last_state SLEEP (the FSM's start state). */
void indicator_init(indicator_t *ind, const indicator_cfg_t *cfg);

/* A *_PRESS edge: green restarts its ON phase now (the §9 "LED reacts" feedback, ADR-005). */
void indicator_note_press(indicator_t *ind, uint32_t now_ms);

/* After a fault reset: show `flashes` red flashes (the reset-reason code, ADR-003) from now_ms, once. */
void indicator_start_reset_code(indicator_t *ind, uint8_t flashes, uint32_t now_ms);

/* The four LED levels for this moment. load_duty = blue duty for the current load (the mapping
 * with the 10 mg noise floor stays in the control task, T08). now_ms may wrap. */
indicator_leds_t indicator_update(indicator_t *ind, fsm_state_t state, uint32_t now_ms, uint8_t load_duty,
                                  indicator_overlay_t overlay);
