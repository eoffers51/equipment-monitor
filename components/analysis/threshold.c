#include "threshold.h"

bool threshold_init(threshold_t *t, int32_t warn_on, int32_t warn_off, int32_t alarm_on, int32_t alarm_off,
                    uint32_t qualify_ms)
{
    /* The ladder must be in order, or the dead bands overlap and the rules below contradict each other. */
    if (!(warn_off < warn_on && warn_on <= alarm_off && alarm_off < alarm_on)) {
        return false;
    }
    *t = (threshold_t){
        .warn_on = warn_on,
        .warn_off = warn_off,
        .alarm_on = alarm_on,
        .alarm_off = alarm_off,
        .qualify_ms = qualify_ms,
        .level = LEVEL_NORMAL,
    };
    return true;
}

/* Grow a timer while its condition holds, reset it the moment the condition breaks.
 * Saturates instead of wrapping: after 49 days of ALARM a wrapped timer would restart at 0. */
static uint32_t timer_step(uint32_t timer_ms, bool holds, uint32_t dt_ms)
{
    if (!holds) {
        return 0U;
    }
    return (dt_ms > UINT32_MAX - timer_ms) ? UINT32_MAX : timer_ms + dt_ms;
}

bool threshold_feed(threshold_t *t, int32_t value, uint32_t dt_ms, threshold_level_t *new_level)
{
    t->above_warn_ms = timer_step(t->above_warn_ms, value >= t->warn_on, dt_ms);
    t->above_alarm_ms = timer_step(t->above_alarm_ms, value >= t->alarm_on, dt_ms);
    t->below_warn_ms = timer_step(t->below_warn_ms, value < t->warn_off, dt_ms);
    t->below_alarm_ms = timer_step(t->below_alarm_ms, value < t->alarm_off, dt_ms);

    const uint32_t q = t->qualify_ms;
    threshold_level_t next = t->level;

    switch (t->level) {
    case LEVEL_NORMAL:
        if (t->above_alarm_ms > q) {
            next = LEVEL_ALARM;
        } else if (t->above_warn_ms > q) {
            next = LEVEL_WARNING;
        }
        break;
    case LEVEL_WARNING:
        if (t->above_alarm_ms > q) {
            next = LEVEL_ALARM;
        } else if (t->below_warn_ms > q) {
            next = LEVEL_NORMAL;
        }
        break;
    case LEVEL_ALARM:
        if (t->below_alarm_ms > q) {
            /* Fell fast enough to be under warn_off for long enough too: skip WARNING. */
            next = (t->below_warn_ms > q) ? LEVEL_NORMAL : LEVEL_WARNING;
        }
        break;
    default:
        next = LEVEL_NORMAL; /* corrupted state: fall back to the safe start */
        break;
    }

    if (next == t->level) {
        return false;
    }
    t->level = next;
    *new_level = next;
    return true;
}

const char *threshold_level_name(threshold_level_t level)
{
    switch (level) {
    case LEVEL_NORMAL:
        return "NORMAL";
    case LEVEL_WARNING:
        return "WARNING";
    case LEVEL_ALARM:
        return "ALARM";
    default:
        return "?";
    }
}
