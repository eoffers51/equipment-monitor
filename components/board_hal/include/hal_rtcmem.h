#pragma once

/*
 * hal_rtcmem: memory that survives reboots, crashes and deep sleep (ADR-002, ADR-003).
 * Both areas are RTC_NOINIT_ATTR: nobody initialises them, so after power-up they hold noise
 * and the caller must validate them. Plain C types only, so callers never need an ESP-IDF header.
 *
 * - The black-box area is just bytes: board_hal does not know the blackbox layout (that would make
 *   the HAL depend on a logic component). blackbox_open() checks the size and the contents.
 * - The culprit area holds the text of the last task-watchdog report. The TWDT ISR hook (T14,
 *   hal_wdt.c) writes it; the next boot takes it once and appends it to the RESET entry.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Bytes reserved for the black box: the T13 limit (the blackbox store itself is 532). */
#define HAL_RTCMEM_BLACKBOX_BYTES 600U

/** Longest culprit text kept, without the terminating 0 (longer text is cut). */
#define HAL_RTCMEM_CULPRIT_MAX 43U

/** The black-box area: 4-byte aligned, HAL_RTCMEM_BLACKBOX_BYTES long; *len (may be NULL) gets the size.
 *  The same address on every boot, so the old contents are found again after a reset. */
void *hal_rtcmem_blackbox(size_t *len);

/** Store the culprit text (copied, cut to HAL_RTCMEM_CULPRIT_MAX). Safe from an ISR: no locks,
 *  no logging, no library calls. Only hal_wdt calls it (T14). */
void hal_rtcmem_culprit_set(const char *text);

/** If a valid culprit is stored, copy it to out (always 0-terminated, cut to out_len - 1), clear the
 *  store and return true. Otherwise (none, or power-up noise) clear it, set out to "" and return false. */
bool hal_rtcmem_culprit_take(char *out, size_t out_len);

/** Store the learned ambient temperature (0.01 degC). Kept across resets, crashes and deep sleep;
 *  lost on power-off (and on an EN reset on this board), like the black box. Task context. */
void hal_rtcmem_ambient_set(int32_t centi);

/** If a valid ambient is stored, write it to *centi and return true. After power-up the area holds
 *  noise: a magic word and an inverted copy must both match, else false. */
bool hal_rtcmem_ambient_get(int32_t *centi);
