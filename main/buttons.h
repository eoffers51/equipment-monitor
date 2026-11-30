#pragma once

/*
 * buttons: the 1 kHz tick (hal_tick) samples BTN_ACK and BTN_MODE, feeds the button_decoder and sends
 * each event to the control task (T10, ADR-005). The tick ISR runs on the core that calls
 * buttons_start().
 */

#include <stdbool.h>
#include <stdint.h>

/** Button inputs, decoder and tick. Call once from app_main, AFTER control_task_start(): the first
 *  event goes into its queue. Returns false if a pin or the timer could not be set up. */
bool buttons_start(void);

/** Decoder FIFO overflows since boot (should stay 0). */
uint32_t buttons_fifo_overflows(void);

/** T15: true when the decoder has nothing in progress (no press, no double-press window, nothing
 *  queued). Light sleep pauses the tick, so the control task sleeps only when this is true. */
bool buttons_idle(void);

/** How long both buttons have been held right now, ms (0 if not both). Written by the ISR. */
uint32_t buttons_chord_held_ms(void);
