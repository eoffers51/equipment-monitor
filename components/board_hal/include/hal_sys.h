#pragma once

/*
 * hal_sys: chip-level system facts (reset reason, heap, IDF version).
 * Plain C types only, so callers never need an ESP-IDF header.
 */

#include <stdbool.h>
#include <stdint.h>

/** Reset reason: the esp_reset_reason_t number and a short name such as "POWERON". */
typedef struct {
    int code;         /**< Numeric esp_reset_reason_t value (1 = power-on, 3 = software, ...). */
    const char *name; /**< Short static name, never NULL ("UNKNOWN" if not recognised). */
} hal_reset_reason_t;

/* esp_reset_reason_t ESP_RST_DEEPSLEEP, so main/ can test for it without an IDF header (T16). */
#define HAL_RESET_DEEPSLEEP 8

/** Short name of an esp_reset_reason_t code ("POWERON", "SW", ...; "UNKNOWN" if not recognised).
 *  For codes read back from the black box, which stores only the number. */
const char *hal_sys_reset_reason_name(int code);

/** True if `code` is a fault reset: PANIC, INT_WDT, TASK_WDT, WDT, BROWNOUT or CPU_LOCKUP (T14, ADR-003).
 *  After one of these the red LED shows the code as flashes (§5). Power-on, RST pin, esp_restart() and
 *  deep-sleep wake are not faults: false. */
bool hal_sys_reset_was_fault(int code);

/** Return why the chip last started, as a code and a name. */
hal_reset_reason_t hal_sys_reset_reason(void);

/** Return the bytes of heap free right now. */
uint32_t hal_sys_free_heap(void);

/** Return the lowest free-heap value seen since boot (the "low-water mark"). */
uint32_t hal_sys_min_free_heap(void);

/** Return the ESP-IDF version string the firmware was built with, e.g. "v6.0.2". */
const char *hal_sys_idf_version(void);

/** Restart the chip now (software reset); the next boot reports reset reason SW. Does not return. */
void hal_sys_restart(void);
