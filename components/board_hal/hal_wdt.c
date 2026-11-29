#include "hal_wdt.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_task_wdt.h"
#include "hal_rtcmem.h"

esp_err_t hal_wdt_subscribe_self(void)
{
    /* NULL = the calling task. The TWDT allocates one list entry here (a small calloc): boot time only,
     * never in the steady state (§9). */
    return esp_task_wdt_add(NULL);
}

esp_err_t hal_wdt_feed(void)
{
    /* Marks the calling task's entry as "has reset". The hardware timer itself restarts only once all
     * entries are marked (task_wdt.c, v6.1.1), so this is cheap: a lock, a list walk of 2 entries. */
    return esp_task_wdt_reset();
}

/* ---- Culprit capture (T14 step 3, ADR-003) ----------------------------------------------------
 * esp_task_wdt_print_triggered_tasks(handler, opaque, ...) calls handler(opaque, piece) once per piece
 * of its report, in this order (task_wdt.c:790-819, v6.1.1):
 *     caption, then per hung task: "\n - ", <name>, " (CPU n)"
 * So a piece that starts with '\n' says "the NEXT piece is a name". We keep only the names, joined
 * with ',', e.g. "control" or "sampler,control".
 *
 * This runs inside the watchdog ISR during a fatal error: no logging, no locks, no malloc, no library
 * calls (not even strlen). The TWDT interrupt is allocated without ESP_INTR_FLAG_IRAM
 * (task_wdt_impl_timergroup.c:117, flags 0), so the cache is on when it runs and this code may stay in
 * flash: no IRAM_ATTR needed. */

typedef struct {
    char text[HAL_RTCMEM_CULPRIT_MAX + 1];
    uint32_t len;
    bool next_is_name;
} culprit_buf_t;

static void culprit_piece(void *opaque, const char *msg)
{
    culprit_buf_t *b = (culprit_buf_t *)opaque;
    if (msg == NULL) {
        return;
    }
    if (msg[0] == '\n') { /* the "\n - " separator: a name follows */
        b->next_is_name = true;
        return;
    }
    if (!b->next_is_name) { /* the caption or a " (CPU n)" suffix */
        return;
    }
    b->next_is_name = false;
    if (b->len > 0U && b->len < HAL_RTCMEM_CULPRIT_MAX) {
        b->text[b->len++] = ',';
    }
    for (uint32_t i = 0; msg[i] != '\0' && b->len < HAL_RTCMEM_CULPRIT_MAX; i++) {
        b->text[b->len++] = msg[i];
    }
    b->text[b->len] = '\0';
}

/* Our definition of IDF's hook. task_wdt_isr() calls it after its own report and before the panic
 * (task_wdt.c:503), only on a timeout. esp_task_wdt.h declares it __attribute__((weak)), so this
 * definition is weak too (nm shows "W"). It is still linked because nothing else defines it and the
 * tasks' calls to hal_wdt_feed() pull this object file in. Checked: nm of the .elf lists it. */
void esp_task_wdt_isr_user_handler(void)
{
    culprit_buf_t b = {.len = 0U, .next_is_name = false};
    b.text[0] = '\0';
    (void)esp_task_wdt_print_triggered_tasks(culprit_piece, &b, NULL);
    hal_rtcmem_culprit_set(b.text); /* RTC RAM: survives the panic reset; the next boot takes it */
}
