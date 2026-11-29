#pragma once

/*
 * hal_tick: one periodic hardware-timer interrupt (gptimer, 1 MHz counter), the time base for the
 * button decoder (T10, ADR-005). There is one tick in this project, so the state is a single static
 * instance, not a handle.
 *
 * The callback runs IN THE ISR: it may only do short, non-blocking work (read pins, feed the decoder,
 * xQueueSendFromISR). It returns true if it woke a higher-priority task, so the ISR can switch to
 * that task right away instead of at the next FreeRTOS tick.
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef bool (*hal_tick_cb_t)(void *arg);

typedef struct {
    uint32_t ticks;      /* callbacks since hal_tick_start() */
    uint32_t isr_max_ns; /* longest callback incl. the HAL wrapper, since the last hal_tick_get_stats() */
} hal_tick_stats_t;

/** Start calling `cb(arg)` every `period_us` µs. The interrupt is allocated on the CALLING core.
 *  Call once. Returns ESP_ERR_INVALID_STATE if already started, or the gptimer driver's error. */
esp_err_t hal_tick_start(uint32_t period_us, hal_tick_cb_t cb, void *arg);

/** Copy the statistics and restart the maximum (so each read covers one period). Call from a task. */
void hal_tick_get_stats(hal_tick_stats_t *out);
