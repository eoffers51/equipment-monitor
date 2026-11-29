#include "control_task.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "app_config.h"
#include "hal_ledc.h"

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

static TaskHandle_t s_task;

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

static void control_task(void *arg)
{
    (void)arg;
    window_stats_t ws = {0};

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
            ws.duty = blue_duty_for(evt.window.rms_mg);
            if (hal_ledc_set_duty(ws.duty) != ESP_OK) {
                ws.ledc_err++;
            }
            /* Counting windows, not reading a clock: 20 windows = 1000 samples = 1 s of MPU time. */
            if (ws.windows >= APP_CONTROL_LOG_EVERY_WINDOWS) {
                log_windows(&ws);
                ws = (window_stats_t){0};
            }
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
        s_drops++; /* only the sampler posts in T08: one writer, so ++ needs no lock */
        return false;
    }
    return true;
}
