#pragma once

/*
 * hal_sleep: light sleep for the standby cycle (T15, ADR-004). Deep sleep comes in T16.
 * The only place that calls esp_sleep_* (ADR-006). The result is a bit mask, so the caller can log
 * "wake=TIMER" / "wake=GPIO" and tell a real sleep from one that was skipped.
 */

#include <stdint.h>

/* Why the CPU woke up (more than one bit can be set if both came in the same moment). */
#define HAL_WAKE_TIMER 0x01U /* the deadline was reached */
#define HAL_WAKE_GPIO 0x02U  /* a pin in gpio_mask was LOW (a button) */
#define HAL_WAKE_OTHER 0x04U /* any other wake source (none is enabled in this project) */

/* Why the CPU did NOT sleep. Exactly one of these, and no HAL_WAKE_* bit, when it returned at once. */
#define HAL_SLEEP_SKIPPED_SHORT 0x10U /* the deadline is past or closer than HAL_SLEEP_MIN_US */
#define HAL_SLEEP_SKIPPED_PIN 0x20U   /* a pin in gpio_mask is already LOW: it would wake at once */
#define HAL_SLEEP_REJECTED 0x40U      /* esp_light_sleep_start() refused (returned an error) */

/* Shorter sleeps are not worth it: entering and leaving light sleep costs a few hundred µs of its own,
 * and IDF refuses a timer wake that is too close (ESP_ERR_SLEEP_TOO_SHORT_SLEEP_DURATION). */
#define HAL_SLEEP_MIN_US 1000

/** Light-sleep until the µs time `deadline_us` (hal_time_now_us() clock) or until any GPIO whose bit
 *  is set in `gpio_mask` reads LOW, whichever comes first. Both cores stop; RAM, the pins' levels
 *  and the RTC timer stay. The FreeRTOS tick and the 1 kHz button tick pause.
 *  It does not sleep (returns HAL_SLEEP_SKIPPED_*) when the deadline is too close or a pin is
 *  already LOW, so a held button never turns into a burst of zero-length sleeps.
 *  The deadline is absolute on purpose: the caller adds 100 ms to the previous deadline, not to
 *  "now", so the time spent awake does not stretch the cycle.
 *  Console UART: IDF's default handling (ESP_SLEEP_AUTO_FLUSH_SUSPEND_UART) suspends it and
 *  resumes after the wake, so a log line is delayed, not lost.
 *  Returns HAL_WAKE_* bits after a real sleep, or one HAL_SLEEP_* bit. Task context only. */
uint32_t hal_sleep_light_until(int64_t deadline_us, uint64_t gpio_mask);
