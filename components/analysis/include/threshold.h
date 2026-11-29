#pragma once

/* threshold: NORMAL / WARNING / ALARM for one signal, with hysteresis and time qualification
 * (TASKS.md T09, §2). Part of the hardware-free `analysis` component (ADR-006): plain C11.
 *
 * Rules (T09 checkpoint 1):
 * - Four thresholds, warn_off < warn_on <= alarm_off < alarm_on. "Above" means value >= on,
 *   "below" means value < off. Between off and on (the dead band) the level never changes.
 * - Every feed adds its dt_ms to each timer whose condition holds and resets the others to 0,
 *   so a timer is the time the condition has held CONTINUOUSLY.
 * - A level changes once its timer is strictly MORE than qualify_ms ("longer than 200 ms", §2).
 *   With 50 ms windows that is the 5th window above; with 500 ms (standby) the 1st.
 * - Rising may skip WARNING (NORMAL -> ALARM), and so may falling (ALARM -> NORMAL).
 * The caller owns the state (no malloc, §9): one threshold_t per signal. */

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LEVEL_NORMAL = 0,
    LEVEL_WARNING = 1,
    LEVEL_ALARM = 2,
} threshold_level_t;

typedef struct {
    int32_t warn_on;
    int32_t warn_off;
    int32_t alarm_on;
    int32_t alarm_off;
    uint32_t qualify_ms;
    threshold_level_t level;
    uint32_t above_warn_ms;  /* continuous time with value >= warn_on */
    uint32_t above_alarm_ms; /* continuous time with value >= alarm_on */
    uint32_t below_warn_ms;  /* continuous time with value < warn_off */
    uint32_t below_alarm_ms; /* continuous time with value < alarm_off */
} threshold_t;

/* Starts at LEVEL_NORMAL with all timers 0. Returns false (and leaves *t unusable) if the four
 * values are not ordered warn_off < warn_on <= alarm_off < alarm_on. */
bool threshold_init(threshold_t *t, int32_t warn_on, int32_t warn_off, int32_t alarm_on, int32_t alarm_off,
                    uint32_t qualify_ms);

/* One value covering the last dt_ms. Returns true only when the level changed, and then writes the
 * new level to *new_level; returns false ("no change") otherwise. */
bool threshold_feed(threshold_t *t, int32_t value, uint32_t dt_ms, threshold_level_t *new_level);

/* "NORMAL", "WARNING", "ALARM" (for log lines). */
const char *threshold_level_name(threshold_level_t level);
