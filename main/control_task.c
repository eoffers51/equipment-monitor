#include "control_task.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "app_config.h"
#include "board_pins.h"
#include "buttons.h"
#include "hal_gpio.h"
#include "hal_ledc.h"
#include "hal_tick.h"
#include "hal_time.h"
#include "threshold.h"

static const char *TAG = "control";

#define CENTI_PER_DEGREE 100

/* The event queue: static storage, created once at boot, no heap use later (§9). */
static StaticQueue_t s_evt_qbuf;
static uint8_t s_evt_storage[APP_CONTROL_QUEUE_LEN * sizeof(app_evt_t)];
static QueueHandle_t s_evt_q;

/* Events that did not fit. Written only by the posting side, read here for the log line. A 32-bit
 * aligned load/store is a single instruction on the ESP32-S3, so the reader never sees half a value;
 * volatile makes the compiler re-read it every time instead of keeping a copy in a register. */
static volatile uint32_t s_drops;
static volatile uint32_t s_isr_drops; /* the same for control_post_from_isr(): only the tick ISR writes it */

static TaskHandle_t s_task;

/* §2 levels, one per signal. Only this task touches them. */
static threshold_t s_vib;
static threshold_t s_temp;
static bool s_thresholds_ok;

/* §5: blue brightness proportional to the vibration level above the sensor's own noise.
 * Moves into `indicator` in T12.
 * Both ends handled BEFORE the arithmetic: at or below the floor the subtraction would wrap around
 * (unsigned 6 - 10 = 4294967292), and above full scale the product could overflow. In between,
 * the biggest product is 389 × 255 = 99195. */
static uint32_t blue_duty_for(uint32_t rms_mg)
{
    if (rms_mg <= APP_BLUE_NOISE_FLOOR_MG) {
        return 0U;
    }
    if (rms_mg >= APP_BLUE_FULL_SCALE_MG) {
        return APP_BLUE_DUTY_MAX;
    }
    return ((rms_mg - APP_BLUE_NOISE_FLOOR_MG) * APP_BLUE_DUTY_MAX) /
           (APP_BLUE_FULL_SCALE_MG - APP_BLUE_NOISE_FLOOR_MG);
}

/* Once-a-second summary of the windows, so the log shows both the typical and the worst window. */
typedef struct {
    uint32_t windows;
    uint32_t rms_max_mg;
    uint32_t duty;     /* blue duty set for the last window */
    uint32_t ledc_err; /* hal_ledc_set_duty failures */
    analysis_result_t last;
} window_stats_t;

/* T10: once a second, the tick's health: ticks in the last second (1000), longest ISR, losses. */
static void log_tick_stats(void)
{
    static uint32_t ticks_before;
    hal_tick_stats_t ts;
    hal_tick_get_stats(&ts);
    const uint32_t per_s = ts.ticks - ticks_before; /* unsigned: right across a wrap */
    ticks_before = ts.ticks;
    ESP_LOGI(TAG, "tick ticks=%" PRIu32 " isr_max_ns=%" PRIu32 " isr_drops=%" PRIu32 " fifo_ovf=%" PRIu32, per_s,
             ts.isr_max_ns, s_isr_drops, buttons_fifo_overflows());
}

static void log_windows(const window_stats_t *ws)
{
    const analysis_result_t *w = &ws->last;
    const unsigned stack_free = (unsigned)uxTaskGetStackHighWaterMark(NULL);
    if (w->n_temp == 0U) {
        ESP_LOGI(TAG,
                 "vib_rms_mg=%" PRIu32 " max=%" PRIu32 " duty=%" PRIu32 " temp=n/a windows=%" PRIu32 " drops=%" PRIu32
                 " ledc_err=%" PRIu32 " stack_free=%u",
                 w->rms_mg, ws->rms_max_mg, ws->duty, ws->windows, s_drops, ws->ledc_err, stack_free);
        return;
    }
    /* Signed 0.01 degC as "-1.05" without float (same method as the sampler's report). */
    const int32_t t = w->temp_mean_centi;
    const char *sign = (t < 0) ? "-" : "";
    const int32_t t_mag = (t < 0) ? -t : t;
    ESP_LOGI(TAG,
             "vib_rms_mg=%" PRIu32 " max=%" PRIu32 " duty=%" PRIu32 " temp=%s%" PRId32 ".%02" PRId32 " n=%" PRIu32
             "/%" PRIu32 " windows=%" PRIu32 " drops=%" PRIu32 " ledc_err=%" PRIu32 " stack_free=%u",
             w->rms_mg, ws->rms_max_mg, ws->duty, sign, t_mag / CENTI_PER_DEGREE, t_mag % CENTI_PER_DEGREE, w->n_accel,
             w->n_temp, ws->windows, s_drops, ws->ledc_err, stack_free);
}

/* Milliseconds since boot from the FreeRTOS tick (1 tick = 1 ms, CONFIG_FREERTOS_HZ=1000). Both T09
 * log lines use this clock, so the gap between them is exact to a tick. */
static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

/* Signed 0.01 degC as "-1.05" without float. */
#define CENTI_FMT "%s%" PRId32 ".%02" PRId32
#define CENTI_ARGS(c)                                                                                                  \
    ((c) < 0) ? "-" : "", (((c) < 0) ? -(c) : (c)) / CENTI_PER_DEGREE, (((c) < 0) ? -(c) : (c)) % CENTI_PER_DEGREE

/* T09: both signals through their thresholds, one log line per level change (never per window). */
static void feed_thresholds(const analysis_result_t *w)
{
    if (!s_thresholds_ok) {
        return;
    }
    /* The window's real length: 50 good samples at 1 kHz = 50 ms. From the sample count, not a
     * constant, so the qualification stays in milliseconds whatever the window holds. */
    const uint32_t dt_ms = (w->n_accel * 1000U) / APP_SAMPLE_RATE_HZ;
    const uint32_t t = now_ms();
    /* rms_mg is unsigned; the thresholds take int32. Clamp so a crazy value cannot turn negative. */
    const int32_t vib = (w->rms_mg > (uint32_t)INT32_MAX) ? INT32_MAX : (int32_t)w->rms_mg;

    const threshold_level_t vib_from = s_vib.level;
    threshold_level_t to;
    if (threshold_feed(&s_vib, vib, dt_ms, &to)) {
        ESP_LOGI(TAG, "level vib %s->%s t=%" PRIu32 " value=%" PRId32 " mg", threshold_level_name(vib_from),
                 threshold_level_name(to), t, vib);
    }

    /* No temperature in this window (BMP280 missing or failed): no time passes for it either. */
    if (w->n_temp > 0U) {
        const threshold_level_t temp_from = s_temp.level;
        if (threshold_feed(&s_temp, w->temp_mean_centi, dt_ms, &to)) {
            ESP_LOGI(TAG, "level temp %s->%s t=%" PRIu32 " value=" CENTI_FMT " C", threshold_level_name(temp_from),
                     threshold_level_name(to), t, CENTI_ARGS(w->temp_mean_centi));
        }
    }
}

/* T10 step 5: log every button event; on every press edge toggle the green LED FIRST and only then log,
 * because the log line takes milliseconds. lat_us = contact -> event left the ISR (debounce + tick),
 * lat_led_us = contact -> LED pin changed (adds the queue and this task's wake-up): the §9 figure. */
static void handle_button(const app_btn_evt_t *b)
{
    static bool green_on;
    const btn_event_type_t type = b->ev.type;
    const char *name = button_decoder_event_name(type);
    if (type == BTN_ACK_PRESS || type == BTN_MODE_PRESS) {
        green_on = !green_on;
        (void)hal_gpio_led_set(PIN_LED_GREEN, green_on); /* TEMPORARY T10 feedback; T12's indicator owns green */
        const int64_t t_led_us = hal_time_now_us();
        ESP_LOGI(TAG, "btn %s t=%" PRIu32 " lat_us=%" PRId64 " lat_led_us=%" PRId64, name, now_ms(),
                 b->t_isr_us - b->t_edge_us, t_led_us - b->t_edge_us);
    } else {
        ESP_LOGI(TAG, "btn %s t=%" PRIu32, name, now_ms());
    }
}

static void control_task(void *arg)
{
    (void)arg;
    window_stats_t ws = {0};

    s_thresholds_ok = threshold_init(&s_vib, APP_VIB_WARN_ON_MG, APP_VIB_WARN_OFF_MG, APP_VIB_ALARM_ON_MG,
                                     APP_VIB_ALARM_OFF_MG, APP_QUALIFY_MS) &&
                      threshold_init(&s_temp, APP_TEMP_WARN_ON_CENTI, APP_TEMP_WARN_OFF_CENTI, APP_TEMP_ALARM_ON_CENTI,
                                     APP_TEMP_ALARM_OFF_CENTI, APP_QUALIFY_MS);
    if (!s_thresholds_ok) {
        /* A typo in app_config.h: say so loudly at boot instead of silently never alarming. */
        ESP_LOGE(TAG, "thresholds out of order in app_config.h: no levels");
    }

    while (1) {
        app_evt_t evt;
        /* 10 ms timeout: nothing to do yet without an event, but T12 runs the LED patterns here. */
        if (xQueueReceive(s_evt_q, &evt, pdMS_TO_TICKS(APP_CONTROL_LOOP_MS)) != pdTRUE) {
            continue;
        }

        switch (evt.type) {
        case EVT_WINDOW:
            ws.windows++;
            ws.last = evt.window;
            if (evt.window.rms_mg > ws.rms_max_mg) {
                ws.rms_max_mg = evt.window.rms_mg;
            }
            /* T08 step 4: every window (20 Hz), so the LED follows the vibration within 50 ms.
             * Only this task touches LEDC (the driver is not thread-safe, hal_ledc.h). */
            feed_thresholds(&evt.window);
            ws.duty = blue_duty_for(evt.window.rms_mg);
            if (hal_ledc_set_duty(ws.duty) != ESP_OK) {
                ws.ledc_err++;
            }
            /* Counting windows, not reading a clock: 20 windows = 1000 samples = 1 s of MPU time. */
            if (ws.windows >= APP_CONTROL_LOG_EVERY_WINDOWS) {
                log_windows(&ws);
                log_tick_stats();
                ws = (window_stats_t){0};
            }
            break;
        case EVT_BUTTON:
            handle_button(&evt.button);
            break;
        default:
            break;
        }
    }
}

bool control_task_start(void)
{
    s_evt_q = xQueueCreateStatic(APP_CONTROL_QUEUE_LEN, sizeof(app_evt_t), s_evt_storage, &s_evt_qbuf);
    /* Stack and TCB allocated once at boot, never in the loop (§9). */
    const BaseType_t created = xTaskCreatePinnedToCore(control_task, "control", APP_CONTROL_STACK_BYTES, NULL,
                                                       APP_CONTROL_PRIO, &s_task, APP_CONTROL_CORE);
    return created == pdPASS;
}

bool control_post(const app_evt_t *evt)
{
    /* Timeout 0: the caller is the 1 kHz sampler; waiting for room would stall the next sample. */
    if (s_evt_q == NULL || xQueueSend(s_evt_q, evt, 0) != pdTRUE) {
        s_drops++; /* only the sampler posts from a task: one writer, so ++ needs no lock */
        return false;
    }
    return true;
}

bool control_post_from_isr(const app_evt_t *evt, BaseType_t *woke)
{
    /* FromISR: never blocks. *woke tells the ISR whether the control task now outranks what it
     * interrupted, so the ISR can switch to it at once (that is part of the §9 latency). */
    if (s_evt_q == NULL || xQueueSendFromISR(s_evt_q, evt, woke) != pdTRUE) {
        s_isr_drops++;
        return false;
    }
    return true;
}
