#pragma once

/* ambient: the temperature baseline the §2 temperature thresholds are relative to (T18).
 * Part of the hardware-free `analysis` component (ADR-006): plain C11, host-tested.
 *
 * Rules:
 * - Learning: the baseline is the mean of the first `learn_windows` window means after power-on.
 *   A mean outside min..max (sensor fault, or switched on next to a hot machine) is not believed:
 *   the fixed default is used instead.
 * - After that the baseline may only go DOWN, in steps of at least `step_centi`, and only when the
 *   caller allows it (the temperature level is NORMAL). Learned while the sensor was still warm, it
 *   corrects itself as the sensor cools; a hot machine never raises it, so an alarm cannot "learn
 *   itself away".
 * - It never goes below min_centi: one wrong reading (a bus glitch read as -40 degC) must not pull
 *   the thresholds down for good and leave the device in ALARM until the next power-off.
 * The caller owns the state (no malloc, §9) and stores the value across resets (hal_rtcmem). */

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int32_t min_centi; /* plausible room temperature, 0.01 degC */
    int32_t max_centi;
    int32_t default_centi;  /* used when the learned mean is not plausible */
    uint32_t learn_windows; /* window means averaged for the first baseline, >= 1 */
    int32_t step_centi;     /* the baseline follows a colder sensor down in steps of this size, >= 1 */
} ambient_cfg_t;

typedef enum {
    AMBIENT_UNCHANGED = 0, /* nothing new (still learning, or no colder reading) */
    AMBIENT_MEASURED,      /* learning finished: the baseline is the measured mean */
    AMBIENT_DEFAULTED,     /* learning finished, the mean was not plausible: the default is used */
    AMBIENT_LOWERED,       /* a colder reading moved the baseline down */
} ambient_result_t;

typedef struct {
    ambient_cfg_t cfg;
    bool known;
    int32_t centi; /* the baseline, valid when known */
    int64_t sum;   /* learning: sum of the window means so far */
    uint32_t n;    /* learning: how many */
} ambient_t;

/* Starts "not known". Returns false if the configuration makes no sense
 * (min <= default <= max, learn_windows >= 1, step_centi >= 1). */
bool ambient_init(ambient_t *a, const ambient_cfg_t *cfg);

/* A baseline kept from before a reset (RTC RAM). Returns false, and stays "not known" so it is
 * learned again, if the value is outside min..max. */
bool ambient_restore(ambient_t *a, int32_t centi);

/* One window mean. may_lower: the caller's temperature level is NORMAL. Returns what changed;
 * for every result other than AMBIENT_UNCHANGED the caller sets its thresholds from ambient_value(). */
ambient_result_t ambient_feed(ambient_t *a, int32_t mean_centi, bool may_lower);

bool ambient_known(const ambient_t *a);

/* The baseline in 0.01 degC. Only meaningful when ambient_known(). */
int32_t ambient_value(const ambient_t *a);
