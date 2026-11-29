#pragma once

/*
 * control_task: the one task that decides (T08: logs the windows; T09 thresholds, T12 the FSM and
 * the LEDs). It runs on core 0 and waits on one event queue. Everything that happens elsewhere
 * (sampler windows, later buttons and faults) arrives as an app_evt_t.
 */

#include <stdbool.h>

#include "freertos/FreeRTOS.h"

#include "blackbox.h"
#include "events.h"

/** Create the queue (static storage) and the task, pinned to APP_CONTROL_CORE. Call once from
 *  app_main, BEFORE sampler_task_start(), so the queue exists before the first window.
 *  bb: the opened black box (T13). From this call on the control task is its ONLY writer (ADR-002):
 *  the caller must not add to it any more. Returns false if the task could not be created. */
bool control_task_start(blackbox_t *bb);

/** Send an event without waiting (safe from any task, never from an ISR). If the queue is full the
 *  event is dropped and counted, never waited for: the sampler must not block on the control task.
 *  Returns false if it was dropped. */
bool control_post(const app_evt_t *evt);

/** The same from an ISR (T10 tick). Sets *woke to pdTRUE if the control task should run next; the ISR
 *  hands that back to the kernel. Drops are counted separately from control_post()'s (one writer each). */
bool control_post_from_isr(const app_evt_t *evt, BaseType_t *woke);
