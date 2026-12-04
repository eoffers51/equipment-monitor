#include "hal_rtcmem.h"

#include <stdint.h>

#include "esp_attr.h"

/* RTC_NOINIT_ATTR (esp_attr.h) puts a variable in the .rtc_noinit section. The linker script marks it
 * NOLOAD (esp_system/ld/esp32s3/sections.ld.in, v6.1.1): the flash image has no bytes for it and the
 * startup code neither copies nor zeroes it. With CONFIG_ESP32S3_RTCDATA_IN_FAST_MEM off (our sdkconfig)
 * it lands in RTC slow memory at 0x5000_0000, which stays powered in deep sleep.
 *
 * uint32_t elements, not uint8_t: that makes the array 4-byte aligned, which blackbox_open() requires
 * (the store has uint32_t fields). 600 / 4 = 150 elements. */
static RTC_NOINIT_ATTR uint32_t s_blackbox[HAL_RTCMEM_BLACKBOX_BYTES / sizeof(uint32_t)];

/* The culprit has its own small struct, apart from the black box (ADR-002): the ISR writes only here,
 * so a crash in the middle of this write can never damage the event log. The magic says "valid";
 * the length is checked too, because noise could match the magic by chance (1 in 2^32). */
#define CULPRIT_MAGIC 0x43554C50UL /* "CULP" */

typedef struct {
    uint32_t magic;
    uint32_t len;                          /* 0..HAL_RTCMEM_CULPRIT_MAX */
    char text[HAL_RTCMEM_CULPRIT_MAX + 1]; /* 44 bytes: the struct is 52 bytes, a multiple of 4 */
} culprit_t;

static RTC_NOINIT_ATTR culprit_t s_culprit;

void *hal_rtcmem_blackbox(size_t *len)
{
    if (len != NULL) {
        *len = sizeof(s_blackbox);
    }
    return s_blackbox;
}

void hal_rtcmem_culprit_set(const char *text)
{
    /* A hand-written copy instead of strncpy: this runs in the watchdog ISR (T14), and a plain loop
     * cannot block or call into flash-resident library code. magic last: the struct only becomes
     * "valid" once the text and length are complete. */
    uint32_t n = 0;
    s_culprit.magic = 0;
    if (text != NULL) {
        while (n < HAL_RTCMEM_CULPRIT_MAX && text[n] != '\0') {
            s_culprit.text[n] = text[n];
            n++;
        }
    }
    s_culprit.text[n] = '\0';
    s_culprit.len = n;
    s_culprit.magic = CULPRIT_MAGIC;
}

bool hal_rtcmem_culprit_take(char *out, size_t out_len)
{
    const bool valid = (s_culprit.magic == CULPRIT_MAGIC) && (s_culprit.len <= HAL_RTCMEM_CULPRIT_MAX);
    size_t n = 0;
    if (out != NULL && out_len > 0U) {
        if (valid) {
            while (n + 1U < out_len && n < s_culprit.len) {
                out[n] = s_culprit.text[n];
                n++;
            }
        }
        out[n] = '\0';
    }
    /* Taken once: the next boot must not report the same culprit again. */
    s_culprit.magic = 0;
    s_culprit.len = 0;
    s_culprit.text[0] = '\0';
    return valid;
}

/* Learned ambient temperature (T18). Its own tiny struct, like the culprit: magic + value + inverted
 * copy, so power-up noise is never taken for a temperature. */
#define AMBIENT_MAGIC 0x414D4231U /* "AMB1" */

typedef struct {
    uint32_t magic;
    int32_t centi;
    uint32_t inv; /* ~(uint32_t)centi */
} ambient_t;

static RTC_NOINIT_ATTR ambient_t s_ambient;

void hal_rtcmem_ambient_set(int32_t centi)
{
    s_ambient.magic = 0; /* invalid while the two fields change */
    s_ambient.centi = centi;
    s_ambient.inv = ~(uint32_t)centi;
    s_ambient.magic = AMBIENT_MAGIC;
}

bool hal_rtcmem_ambient_get(int32_t *centi)
{
    if (centi == NULL || s_ambient.magic != AMBIENT_MAGIC || s_ambient.inv != ~(uint32_t)s_ambient.centi) {
        return false;
    }
    *centi = s_ambient.centi;
    return true;
}
