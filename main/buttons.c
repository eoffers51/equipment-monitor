#include "buttons.h"

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"

#include "app_config.h"
#include "board_pins.h"
#include "button_decoder.h"
#include "control_task.h"
#include "events.h"
#include "hal_gpio.h"
#include "hal_tick.h"
#include "hal_time.h"

static const char *TAG = "buttons";

#define US_PER_MS 1000

/* Only the tick ISR touches these after buttons_start(). */
static button_decoder_t s_dec;
static uint32_t s_tick_ms; /* the decoder's clock: +1 per tick */
/* T15: "nothing in progress", copied from the decoder at the end of every tick, so the control task
 * reads one bool instead of the ISR's half-updated decoder fields. Same core, aligned byte. */
static volatile bool s_idle = true;

/* IN THE ISR, every 1 ms (ADR-005 option A). Short and non-blocking: two pin reads, one decoder step,
 * and at most one queue send. Never ESP_LOG here. */
static bool tick_cb(void *arg)
{
    (void)arg;
    s_tick_ms++;
    const int64_t now_us = hal_time_now_us();

    bool ack_high = true;
    bool mode_high = true;
    hal_gpio_button_read_both(PIN_BTN_ACK, PIN_BTN_MODE, &ack_high, &mode_high);
    /* Pull-up buttons: LOW = pressed. The decoder only knows "down". */
    const btn_event_t e = button_decoder_feed(&s_dec, !ack_high, !mode_high, s_tick_ms);
    s_idle = button_decoder_idle(&s_dec);
    if (e.type == BTN_NONE) {
        return false;
    }

    const bool is_press = (e.type == BTN_ACK_PRESS || e.type == BTN_MODE_PRESS);
    /* The decoder stamps the contact in ticks (ms); turn it into the µs clock the control task uses:
     * this tick is now_us, the contact was (s_tick_ms - t_edge_ms) ticks earlier. */
    const int64_t t_edge_us = is_press ? (now_us - ((int64_t)(s_tick_ms - e.t_edge_ms) * US_PER_MS)) : 0;
    const app_evt_t evt = {
        .type = EVT_BUTTON,
        .button = {.ev = e, .t_edge_us = t_edge_us, .t_isr_us = now_us},
    };
    BaseType_t woke = pdFALSE;
    (void)control_post_from_isr(&evt, &woke);
    return woke == pdTRUE;
}

bool buttons_start(void)
{
    const button_decoder_cfg_t cfg = {
        .debounce_samples = (uint8_t)APP_BTN_DEBOUNCE_SAMPLES,
        .double_ms = APP_BTN_DOUBLE_MS,
        .long_ms = APP_BTN_LONG_MS,
        .hang_ms = APP_BTN_HANG_MS,
        .crash_ms = APP_BTN_CRASH_MS,
    };
    if (!button_decoder_init(&s_dec, &cfg)) {
        ESP_LOGE(TAG, "button timings out of order in app_config.h");
        return false;
    }
    if (hal_gpio_button_init(PIN_BTN_ACK) != ESP_OK || hal_gpio_button_init(PIN_BTN_MODE) != ESP_OK) {
        ESP_LOGE(TAG, "button pins");
        return false;
    }
    /* T16: a button still down now is the press that woke the chip (or one held through a reset): it is
     * consumed, so a MODE wake press cannot toggle STANDBY -> NORMAL at once (docs/fsm.md). */
    bool ack_high = true;
    bool mode_high = true;
    hal_gpio_button_read_both(PIN_BTN_ACK, PIN_BTN_MODE, &ack_high, &mode_high);
    button_decoder_start_held(&s_dec, !ack_high, !mode_high);
    s_idle = button_decoder_idle(&s_dec);
    if (!ack_high || !mode_high) {
        ESP_LOGI(TAG, "held at boot: ack=%d mode=%d (consumed)", (int)!ack_high, (int)!mode_high);
    }

    /* Started last: from here on the ISR owns s_dec and s_tick_ms. */
    const esp_err_t err = hal_tick_start(APP_TICK_PERIOD_US, tick_cb, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "tick: %s", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "tick %u us on core %d, ack=GPIO%d mode=GPIO%d", (unsigned)APP_TICK_PERIOD_US, xPortGetCoreID(),
             PIN_BTN_ACK, PIN_BTN_MODE);
    return true;
}

uint32_t buttons_fifo_overflows(void)
{
    return s_dec.overflows; /* one aligned 32-bit word, written only by the ISR */
}

uint32_t buttons_chord_held_ms(void)
{
    return button_decoder_chord_held_ms(&s_dec);
}

bool buttons_idle(void)
{
    return s_idle;
}
