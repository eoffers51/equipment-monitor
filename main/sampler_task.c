#include "sampler_task.h"

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"

#include "analysis.h"
#include "app_config.h"
#include "bmp280.h"
#include "bmp280_calc.h"
#include "board_pins.h"
#include "control_task.h"
#include "events.h"
#include "hal_gpio.h"
#include "hal_i2c.h"
#include "hal_time.h"
#include "hal_wdt.h"
#include "mpu6050.h"

static const char *TAG = "sampler";

#define US_PER_MS 1000
#define US_PER_S 1000000
#define CENTI_PER_DEGREE 100

/* Filled by the boot function inside the task, then only read by the task. */
static sampler_config_t s_cfg;
/* Set by sampler_task_start() before the task exists. A static instead of the task argument:
 * C does not allow converting a function pointer to void * and back. */
static sampler_boot_fn_t s_boot;
static TaskHandle_t s_task; /* for the stack check from the logging side */
/* T08: gravity removal + window RMS + temperature mean. Static, not on the stack: 48 bytes the task
 * keeps forever, and only this task touches it. */
static analysis_t s_analysis;

/* T13: total I2C read failures since boot (MPU + BMP280). At the first one and every
 * APP_BB_I2C_FAULT_STEP-th the control task gets an EVT_FAULT for the black box. The sampler must not
 * write the black box itself: it runs on the other core and the black box has one writer (ADR-002).
 * control_post() never waits, so a full queue costs a record, never a sample. */
static uint32_t s_i2c_err_total;

/* T15 handoff. s_park_req is written by the control task (core 0) and read by the sampler (core 1):
 * one aligned bool, volatile so every loop pass reads it again. The binary semaphore is the answer
 * ("parked" / "resumed"); static storage, no heap (§9). */
static volatile bool s_park_req;
static volatile bool s_ready; /* the 1 kHz loop runs: the sampler can be parked */
static StaticSemaphore_t s_ack_buf;
static SemaphoreHandle_t s_ack;
static volatile esp_err_t s_resume_err;

static void count_i2c_fault(void)
{
    s_i2c_err_total++;
    if (s_i2c_err_total == 1U || (s_i2c_err_total % APP_BB_I2C_FAULT_STEP) == 0U) {
        const app_evt_t evt = {.type = EVT_FAULT, .fault = {.kind = APP_FAULT_I2C, .count = s_i2c_err_total}};
        (void)control_post(&evt);
    }
}

/* Per-second statistics, reset after every stats line, so each line describes one second.
 * Only this task touches them: no lock needed. */
typedef struct {
    uint32_t samples;  /* good MPU reads */
    uint32_t i2c_err;  /* failed MPU reads */
    uint32_t no_int;   /* waits that timed out: no edge for APP_SAMPLER_INT_TIMEOUT_MS */
    int64_t dt_min_us; /* ISR timestamp to ISR timestamp (§9: 1000 +- 50) */
    int64_t dt_max_us;
    int64_t read_max_us; /* duration of the 6-byte MPU read */
    int64_t lat_sum_us;  /* ISR timestamp to read start, summed, for the average (meter check) */
    int64_t read_sum_us; /* read durations summed, for the average */
    int64_t dt_sum_us;   /* intervals summed, for the average: shows the MPU's own clock rate */
    uint32_t dt_count;
    uint32_t lost;       /* samples the MPU made that we never read, from gaps in dt (see below) */
    uint32_t temp_reads; /* good BMP280 reads */
    uint32_t temp_err;   /* failed BMP280 reads (bus error or no data yet) */
} sampler_stats_t;

/* T17: whole-run totals, never reset (only a reboot clears them). The per-second stats above are
 * folded in once their second is over, so a value can't be missed even if the logger skipped a line
 * (the report queue overwrites). Only the sampler task writes it; the logger gets a copy. */
typedef struct {
    int64_t dt_min_us;   /* smallest sample interval since boot */
    int64_t dt_max_us;   /* largest sample interval since boot */
    int64_t dt_max_at_s; /* uptime (s) of the second in which dt_max happened: what else was going on? */
    uint32_t samples;
    uint32_t lost;
    uint32_t i2c_err;
    uint32_t no_int;
    uint32_t temp_err;
    uint32_t resumes; /* standby -> active switches seen (T15 resume) */
} sampler_run_t;

/* One second of results, handed to the logging side. The full struct is copied into the queue. */
typedef struct {
    sampler_stats_t st;
    sampler_run_t run;
    uint32_t ovr;
    int32_t temp_centi;
    int16_t x;
    int16_t y;
    int16_t z;
} sampler_report_t;

/* A 1-slot queue with static storage: created at boot, no heap use, nothing allocated later (§9).
 * The sampler OVERWRITES the slot (never waits for the logger), the logger takes it out. */
static StaticQueue_t s_report_qbuf;
static uint8_t s_report_storage[sizeof(sampler_report_t)];
static QueueHandle_t s_report_q;

static void stats_reset(sampler_stats_t *s)
{
    *s = (sampler_stats_t){
        .dt_min_us = INT64_MAX, /* any real dt is smaller, so the first one replaces it */
    };
}

static void run_reset(sampler_run_t *r)
{
    *r = (sampler_run_t){
        .dt_min_us = INT64_MAX,
        .dt_max_at_s = -1,
    };
}

/* Adds one finished second (or the part of a second before a park) to the run totals. */
static void run_fold(sampler_run_t *r, const sampler_stats_t *st, int64_t now_us)
{
    if (st->dt_count > 0U) {
        if (st->dt_min_us < r->dt_min_us) {
            r->dt_min_us = st->dt_min_us;
        }
        if (st->dt_max_us > r->dt_max_us) {
            r->dt_max_us = st->dt_max_us;
            r->dt_max_at_s = now_us / US_PER_S;
        }
    }
    r->samples += st->samples;
    r->lost += st->lost;
    r->i2c_err += st->i2c_err;
    r->no_int += st->no_int;
    r->temp_err += st->temp_err;
}

/* Runs in the CALLER's task (app_main, core 0), never in the sampler: a log line blocks for ms. */
static void log_report(const sampler_report_t *r)
{
    const sampler_stats_t *st = &r->st;
    const uint32_t ovr = r->ovr; /* ISR overruns: an edge while pending; a subset of lost */
    const int32_t temp_centi = r->temp_centi;
    const int16_t x = r->x;
    const int16_t y = r->y;
    const int16_t z = r->z;
    const bool have_dt = st->samples > 1U;
    const int64_t lat_avg = (st->samples > 0U) ? (st->lat_sum_us / st->samples) : -1;
    const int64_t read_avg = (st->samples > 0U) ? (st->read_sum_us / st->samples) : -1;
    /* dt_avg in 0.01 us, because the interesting part is the fraction (1000.00 vs 998.50) */
    const int64_t dt_avg_c = (st->dt_count > 0U) ? ((st->dt_sum_us * 100) / st->dt_count) : -1;
    ESP_LOGI(TAG,
             "samples=%" PRIu32 " lost=%" PRIu32 " ovr=%" PRIu32 " i2c_err=%" PRIu32 " no_int=%" PRIu32
             " dt_min=%" PRId64 " dt_max=%" PRId64 " read_max=%" PRId64 " lat_avg=%" PRId64,
             st->samples, st->lost, ovr, st->i2c_err, st->no_int, have_dt ? st->dt_min_us : -1,
             have_dt ? st->dt_max_us : -1, st->read_max_us, lat_avg);
    /* Smallest free stack of the SAMPLER (bytes), measured from here so the sampler pays nothing. */
    const unsigned stack_free = (s_task != NULL) ? (unsigned)uxTaskGetStackHighWaterMark(s_task) : 0U;
    ESP_LOGI(TAG, "dt_avg=%" PRId64 ".%02" PRId64 " read_avg=%" PRId64 " stack_free=%u", dt_avg_c / 100, dt_avg_c % 100,
             read_avg, stack_free);
    /* T17: the whole run in one line, so the last line of a soak is the result. */
    const sampler_run_t *run = &r->run;
    const bool run_have_dt = run->dt_max_at_s >= 0;
    ESP_LOGI(TAG,
             "run: samples=%" PRIu32 " lost=%" PRIu32 " i2c_err=%" PRIu32 " no_int=%" PRIu32 " temp_err=%" PRIu32
             " dt_min=%" PRId64 " dt_max=%" PRId64 " dt_max_at_s=%" PRId64 " resumes=%" PRIu32,
             run->samples, run->lost, run->i2c_err, run->no_int, run->temp_err, run_have_dt ? run->dt_min_us : -1,
             run_have_dt ? run->dt_max_us : -1, run->dt_max_at_s, run->resumes);

    /* One sample per second for a sanity check: corrected for this chip's offsets (app_config.h). */
    const int32_t cx = (int32_t)x - APP_MPU_OFFSET_X;
    const int32_t cy = (int32_t)y - APP_MPU_OFFSET_Y;
    const int32_t cz = (int32_t)z - APP_MPU_OFFSET_Z;
    const int64_t sum_sq = ((int64_t)cx * cx) + ((int64_t)cy * cy) + ((int64_t)cz * cz);
    const float mag_g = sqrtf((float)sum_sq) / (float)MPU6050_COUNTS_PER_G_2G;
    /* Signed 0.01 degC as "-1.05" without float (same method as the T05 task). */
    const char *sign = (temp_centi < 0) ? "-" : "";
    const int32_t t_mag = (temp_centi < 0) ? -temp_centi : temp_centi;
    ESP_LOGI(TAG, "mag=%.3f g temp=%s%" PRId32 ".%02" PRId32 " C temp_reads=%" PRIu32 " temp_err=%" PRIu32, mag_g, sign,
             t_mag / CENTI_PER_DEGREE, t_mag % CENTI_PER_DEGREE, st->temp_reads, st->temp_err);
}

/* T15: the sampler owns the bus again, so it sets the sensors back to their 1 kHz modes (the new owner
 * configures). Order: BMP280 sleep -> normal (the datasheet has no forced -> normal arrow without sleep
 * if a conversion is still running); the ESP32's INT interrupt ON before the MPU's INT_ENABLE, because
 * INT is latched: an edge we did not see would leave it high, and no edge would come again. */
static esp_err_t resume_sensors(void)
{
    esp_err_t first = ESP_OK;
    if (s_cfg.bmp != HAL_I2C_DEV_INVALID) {
        uint8_t ctrl_meas = 0U;
        esp_err_t err = bmp280_set_mode(s_cfg.bmp, BMP280_MODE_SLEEP, &ctrl_meas);
        if (err == ESP_OK) {
            err = bmp280_set_mode(s_cfg.bmp, BMP280_MODE_NORMAL, &ctrl_meas);
        }
        if (err != ESP_OK) {
            count_i2c_fault();
            first = err;
        }
    }
    /* An edge between "parked" and the control task's hal_gpio_int_enable(false) set "pending" with
     * nobody to read it; clear it, or the first real edge would count as an overrun. */
    hal_gpio_edge_done();
    esp_err_t err = hal_gpio_int_enable(true);
    if (err == ESP_OK) {
        /* T17: clock only. Data-ready comes after MPU6050_CLOCK_SETTLE_MS, in park_here(). */
        err = mpu6050_set_active_clock(s_cfg.mpu);
    }
    if (err != ESP_OK) {
        count_i2c_fault();
        if (first == ESP_OK) {
            first = err;
        }
    }
    return first;
}

/* T15: wait here, without touching the bus, until the control task hands it back. Every
 * APP_SAMPLER_PARK_WAIT_MS the wait ends and the watchdog is fed (decision 2): this loop is the
 * sampler's work now, and if the task ever got stuck somewhere else it would stop feeding. */
static void park_here(void)
{
    (void)xSemaphoreGive(s_ack); /* "parked": the bus belongs to the control task now */
    while (s_park_req) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(APP_SAMPLER_PARK_WAIT_MS));
        (void)hal_wdt_feed();
    }
    s_resume_err = resume_sensors();
    (void)xSemaphoreGive(s_ack); /* "resumed": the control task goes on now, it does not wait for us */

    /* T17 (user's decision a): let the MPU finish its clock change-over BEFORE data-ready is on, so the
     * stretched intervals are never measured (bench: +51 us at 2-6 ms, +13 us at 17-20 ms). Waited HERE,
     * after the ack, so the control task (LEDs, buttons) is not held up; 30 ms is far inside the 1 s
     * watchdog. No sample is lost: none is expected before the first edge (prev_edge_us = -1). */
    vTaskDelay(pdMS_TO_TICKS(MPU6050_CLOCK_SETTLE_MS));
    if (mpu6050_data_ready_enable(s_cfg.mpu) != ESP_OK) {
        count_i2c_fault(); /* INT stays quiet: no_int counts, no sample feeds the TWDT, it names "sampler" */
    }
}

static void sampler_task(void *arg)
{
    (void)arg;
    if (!s_boot(&s_cfg)) {
        ESP_LOGW(TAG, "no MPU-6050, no vibration");
        vTaskDelete(NULL);
        return;
    }

    /* Installed HERE, not in app_main: this task is pinned to APP_SAMPLER_CORE, and the GPIO ISR
     * service is allocated on the core that installs it. */
    const esp_err_t start_err = hal_gpio_edge_start(PIN_MPU_INT, xTaskGetCurrentTaskHandle());
    if (start_err != ESP_OK) {
        ESP_LOGE(TAG, "edge ISR: %s, no vibration", esp_err_to_name(start_err));
        vTaskDelete(NULL); /* a task must never return from its function */
        return;
    }
    ESP_LOGI(TAG, "core=%d prio=%u, edge ISR on GPIO%d", xPortGetCoreID(), (unsigned)uxTaskPriorityGet(NULL),
             PIN_MPU_INT);

    /* T17 (user's decision a): the MPU has been sampling since configure, so its latched INT is
     * already high and makes no edge until a read clears it. Clear it NOW, after the ISR is armed:
     * the next sample then gives an edge within 1 ms, instead of the 100 ms timeout + recovery read
     * that showed up as no_int=1 / ~900 samples in the first second. Data thrown away; no edge,
     * no timestamp, not a sample. If an edge already came in, the loop just reads once more. */
    int16_t discard = 0;
    if (mpu6050_read_accel(s_cfg.mpu, &discard, &discard, &discard) != ESP_OK) {
        count_i2c_fault(); /* the loop's timeout + recovery read still covers this case */
    }
    hal_gpio_edge_done();

    /* T14 (ADR-003): watched from here on, after the slow bring-up (MPU reset alone is 100 ms), so
     * only the 1 kHz loop has to keep the 1 s deadline. A failure is logged, not fatal: the device
     * still measures, it only loses its hang detection, and the boot log says so. */
    const esp_err_t wdt_err = hal_wdt_subscribe_self();
    if (wdt_err != ESP_OK) {
        ESP_LOGE(TAG, "watchdog subscribe: %s", esp_err_to_name(wdt_err));
    }

    const bool have_bmp = (s_cfg.bmp != HAL_I2C_DEV_INVALID);
    analysis_init(&s_analysis, APP_SAMPLE_RATE_HZ, APP_WINDOW_MS);
    sampler_stats_t st;
    stats_reset(&st);
    sampler_run_t run;
    run_reset(&run);
    uint32_t overruns_logged = 0U; /* the ISR's counter is cumulative; the line shows the step */
    uint32_t err_streak = 0U;      /* MPU read failures in a row */
    uint32_t sample_no = 0U;       /* counts good samples, picks every APP_SAMPLER_TEMP_EVERY-th */
    int64_t prev_edge_us = -1;     /* -1: no edge yet, so the first dt is not computed */
    int16_t x = 0;
    int16_t y = 0;
    int16_t z = 0;
    int32_t temp_centi = 0;
    bool bmp_had_data = false; /* T18: see the 0x80000 rule at the BMP280 read below */
    int64_t next_log_us = hal_time_now_us() + ((int64_t)APP_SAMPLER_STATS_PERIOD_MS * US_PER_MS);
    s_ready = true;

    while (1) {
        /* T15: at a sample boundary, never in the middle of a read. */
        if (s_park_req) {
            /* T17: keep the part of the second before the park, it is real 1 kHz data. */
            run_fold(&run, &st, hal_time_now_us());
            park_here();
            run.resumes++;
            /* Back at 1 kHz. The standby gap is not a run of lost samples, and the second the stats
             * were collecting is gone: start both fresh. The partial window is dropped too (the
             * gravity estimate stays). */
            prev_edge_us = -1;
            stats_reset(&st);
            err_streak = 0U;
            sample_no = 0U;
            hal_gpio_edge_t edge_now;
            hal_gpio_edge_get(&edge_now);
            overruns_logged = edge_now.overruns;
            analysis_set_rate(&s_analysis, APP_SAMPLE_RATE_HZ, APP_WINDOW_MS);
            next_log_us = hal_time_now_us() + ((int64_t)APP_SAMPLER_STATS_PERIOD_MS * US_PER_MS);
            ESP_LOGI(TAG, "resumed: 1 kHz, err=%s", esp_err_to_name(s_resume_err));
        }

        /* Sleep until the ISR gives a notification, at most APP_SAMPLER_INT_TIMEOUT_MS.
         * pdTRUE: clear the count on return. 0 means the timeout expired, no edge came. */
        const uint32_t given = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(APP_SAMPLER_INT_TIMEOUT_MS));

        if (given == 0U) {
            st.no_int++;
            /* Recovery read. The INT pin is latched: it makes an edge only after a read cleared it.
             * If it went high while nobody could react (before the ISR was enabled at boot) or the
             * read that should have cleared it failed (bus fault), it stays high and no edge ever
             * comes again. Waiting alone would then wait forever; one read per timeout clears the
             * latch, so the next sample makes an edge again. The data is not used and not counted
             * as a sample: no edge, no timestamp, so it is not part of the 1 kHz stream. */
            if (mpu6050_read_accel(s_cfg.mpu, &x, &y, &z) != ESP_OK) {
                st.i2c_err++;
                count_i2c_fault();
                err_streak++;
                if (err_streak >= APP_SAMPLER_ERR_STREAK_RESET) {
                    (void)hal_i2c_bus_reset();
                    err_streak = 0U;
                }
            }
            prev_edge_us = -1; /* the next dt starts fresh: a gap of 100+ ms is not a sample interval */
        } else {
            hal_gpio_edge_t edge;
            hal_gpio_edge_get(&edge);

            /* The read clears the MPU's latched INT (INT_RD_CLEAR=1) and must finish before
             * hal_gpio_edge_done(): an edge during the read is a sample we did not keep up with. */
            const int64_t t0 = hal_time_now_us();
            const esp_err_t err = mpu6050_read_accel(s_cfg.mpu, &x, &y, &z);
            const int64_t t1 = hal_time_now_us();
            hal_gpio_edge_done();

            if (err == ESP_OK) {
                /* T14: feed ONLY here, after a real data-ready sample was read. Recovery reads (the
                 * timeout branch above) and failed reads never feed: with the INT wire pulled or the
                 * bus stuck, the task keeps looping but produces no samples, and after 1 s the
                 * watchdog names "sampler". */
                (void)hal_wdt_feed();
                st.samples++;
                err_streak = 0U;
                st.lat_sum_us += t0 - edge.t_us;
                st.read_sum_us += t1 - t0;
                if (t1 - t0 > st.read_max_us) {
                    st.read_max_us = t1 - t0;
                }
                /* T08: offsets subtracted in int32 (z - 2541 can leave the int16 range), then analysed.
                 * A window is 50 GOOD samples: a lost one makes the window a little longer, not wrong. */
                analysis_feed_accel(&s_analysis, (int32_t)x - APP_MPU_OFFSET_X, (int32_t)y - APP_MPU_OFFSET_Y,
                                    (int32_t)z - APP_MPU_OFFSET_Z);
            } else {
                st.i2c_err++; /* hal_i2c counted it in hal_i2c_error_count() as well */
                count_i2c_fault();
                err_streak++;
                if (err_streak >= APP_SAMPLER_ERR_STREAK_RESET) {
                    /* Safe without a lock now: this task is the only bus user after boot. */
                    (void)hal_i2c_bus_reset();
                    err_streak = 0U;
                }
            }

            if (prev_edge_us >= 0) {
                const int64_t dt = edge.t_us - prev_edge_us; /* ISR timestamps: task delays are not in it */
                if (dt < st.dt_min_us) {
                    st.dt_min_us = dt;
                }
                if (dt > st.dt_max_us) {
                    st.dt_max_us = dt;
                }
                st.dt_sum_us += dt;
                st.dt_count++;
                /* Lost samples from the gap (user's decision 2026-11-28, experiment a). The INT pin is
                 * latched: while it is high, new samples make NO edge, so no ISR can count them, and
                 * done() clears a pending that a newer edge had set. The timestamps see every gap:
                 * dt of 2 periods = 1 sample missing. Rounded to the nearest whole period, so the
                 * normal +-6 us jitter counts 0. With the MPU's clock 0.14 % off 1000 us the rounding
                 * stays right for gaps up to ~350 samples; longer outages show up as no_int. */
                const int64_t periods = (dt + (APP_SAMPLE_PERIOD_US / 2)) / APP_SAMPLE_PERIOD_US;
                if (periods > 1) {
                    st.lost += (uint32_t)(periods - 1);
                }
            }
            prev_edge_us = edge.t_us;

            /* T07 step 4: BMP280 every 6th good sample = 166.7 Hz, the T05 rate. After done(), so
             * its ~145 us do not count as "MPU sample still pending"; 220 + 145 us still fit
             * well inside the 1000 us before the next edge. */
            if (err == ESP_OK && have_bmp) {
                sample_no++;
                if (sample_no >= APP_SAMPLER_TEMP_EVERY) {
                    sample_no = 0U;
                    int32_t adc_t = 0;
                    esp_err_t terr = bmp280_read_raw_temp(s_cfg.bmp, &adc_t);
                    /* T18 bench find: raw 0x80000 is the reset value ("no data yet") but ALSO a real
                     * reading, 24.15 degC with this chip's calibration (bmp280.h). Every pass through
                     * 24.15 degC was counted as temp_err. Rule from bmp280.h: after the first real
                     * result the registers never return to the reset value, so 0x80000 is data. */
                    if (terr == BMP280_ERR_NO_DATA && bmp_had_data) {
                        terr = ESP_OK; /* adc_t was written for this code too */
                    }
                    if (terr == ESP_OK) {
                        bmp_had_data = true;
                        temp_centi = bmp280_calc_temp_centi(&s_cfg.calib, adc_t);
                        st.temp_reads++;
                        analysis_feed_temp(&s_analysis, temp_centi);
                    } else if (terr != BMP280_ERR_NO_DATA) { /* NO_DATA here: before the first conversion */
                        st.temp_err++;
                        count_i2c_fault();
                    }
                }
            }
        }

        /* T08: every 50 samples one window result goes to the control task (core 0). The post never
         * waits; a full queue is counted as a drop there. ~70 bytes copied every 50 ms. */
        app_evt_t evt = {.type = EVT_WINDOW};
        if (analysis_window_ready(&s_analysis, &evt.window)) {
            (void)control_post(&evt);
        }

        const int64_t now_us = hal_time_now_us();
        if (now_us >= next_log_us) {
            next_log_us += (int64_t)APP_SAMPLER_STATS_PERIOD_MS * US_PER_MS; /* absolute: no drift */
            hal_gpio_edge_t edge;
            hal_gpio_edge_get(&edge);
            const uint32_t ovr = edge.overruns - overruns_logged; /* unsigned: correct across wrap */
            overruns_logged = edge.overruns;
            /* Hand the second over instead of printing it here: ESP_LOGI blocks for milliseconds,
             * and during that time the latched INT makes no edge (T07 checkpoint 3: dt_max 4 ms).
             * xQueueOverwrite copies ~70 bytes and never waits, even if the logger is behind. */
            run_fold(&run, &st, now_us);
            const sampler_report_t report = {
                .st = st, .run = run, .ovr = ovr, .temp_centi = temp_centi, .x = x, .y = y, .z = z};
            (void)xQueueOverwrite(s_report_q, &report);
            stats_reset(&st);
        }
    }
}

bool sampler_task_start(sampler_boot_fn_t boot)
{
    if (boot == NULL) {
        return false;
    }
    s_boot = boot;
    s_ack = xSemaphoreCreateBinaryStatic(&s_ack_buf);
    s_report_q = xQueueCreateStatic(1U, sizeof(sampler_report_t), s_report_storage, &s_report_qbuf);
    /* Stack and TCB allocated once at boot, never in the loop (§9). */
    const BaseType_t created = xTaskCreatePinnedToCore(sampler_task, APP_SAMPLER_TASK_NAME, APP_SAMPLER_STACK_BYTES,
                                                       NULL, APP_SAMPLER_PRIO, &s_task, APP_SAMPLER_CORE);
    return created == pdPASS;
}

bool sampler_report_log(uint32_t wait_ms)
{
    if (s_report_q == NULL) {
        return false; /* no sampler (MPU missing): nothing will ever come */
    }
    sampler_report_t r;
    if (xQueueReceive(s_report_q, &r, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        return false;
    }
    log_report(&r);
    return true;
}

bool sampler_park(uint32_t timeout_ms)
{
    if (!s_ready || s_ack == NULL) {
        return false;
    }
    (void)xSemaphoreTake(s_ack, 0); /* no stale answer from an earlier handoff */
    s_park_req = true;
    if (xSemaphoreTake(s_ack, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        return true;
    }
    /* No answer: withdraw. If it parks just now, it sees the request gone and resumes at once
     * (resume_sensors() is safe to repeat: every write is absolute). */
    s_park_req = false;
    return false;
}

bool sampler_resume(uint32_t timeout_ms)
{
    if (!s_ready || s_ack == NULL) {
        return false;
    }
    (void)xSemaphoreTake(s_ack, 0);
    s_park_req = false;
    xTaskNotifyGive(s_task); /* end its 100 ms wait now instead of at the next timeout */
    if (xSemaphoreTake(s_ack, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;
    }
    return s_resume_err == ESP_OK;
}

bool sampler_wait_ready(uint32_t timeout_ms)
{
    const int64_t end_us = hal_time_now_us() + ((int64_t)timeout_ms * US_PER_MS);
    while (!s_ready) {
        if (hal_time_now_us() >= end_us) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(APP_SAMPLER_READY_POLL_MS));
    }
    return true;
}

const sampler_config_t *sampler_config(void)
{
    return s_ready ? &s_cfg : NULL;
}

void sampler_copy_analysis(analysis_t *out)
{
    *out = s_analysis;
}

void sampler_count_i2c_fault(void)
{
    count_i2c_fault();
}
