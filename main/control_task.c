#include "control_task.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"

#include "ambient.h"
#include "analysis.h"
#include "app_config.h"
#include "bmp280.h"
#include "bmp280_calc.h"
#include "board_pins.h"
#include "buttons.h"
#include "events.h"
#include "hal_gpio.h"
#include "hal_i2c.h"
#include "hal_ledc.h"
#include "hal_rtcmem.h"
#include "hal_sleep.h"
#include "hal_tick.h"
#include "hal_sys.h"
#include "hal_time.h"
#include "hal_wdt.h"
#include "indicator.h"
#include "monitor_fsm.h"
#include "mpu6050.h"
#include "sampler_task.h"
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

/* T12: the device FSM and the LED patterns (docs/fsm.md). Only this task touches them. */
static monitor_fsm_t s_fsm;
static indicator_t s_ind;
static uint32_t s_led_err; /* LED GPIO / LEDC write failures */

/* T13: the black box (opened at boot by app_main). This task is its only writer from
 * control_task_start() on, so no lock is needed (ADR-002). */
static blackbox_t *s_bb;
/* A dump in progress (see dump_blackbox()). It prints from a COPY of the store taken when it starts:
 * events added while it prints go to the real log and cannot shift the copy's indices. Static,
 * 532 bytes, no malloc (§9). */
static struct {
    bool active;
    uint16_t next;   /* next record index to print */
    uint16_t passes; /* loop passes used so far */
    int64_t t0_us;
    int64_t max_part_us; /* longest single pass: what the loop really paid */
    blackbox_store_t copy;
    blackbox_t view; /* .store = &copy */
} s_dump;

/* §5: blue brightness proportional to the vibration level above the sensor's own noise.
 * The mapping stays here (T12): `indicator` only passes the duty through, and blanks it in SLEEP.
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
    uint32_t duty; /* blue duty set for the last window */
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
                 " led_err=%" PRIu32 " state=%s stack_free=%u",
                 w->rms_mg, ws->rms_max_mg, ws->duty, ws->windows, s_drops, s_led_err,
                 monitor_fsm_state_name(monitor_fsm_state(&s_fsm)), stack_free);
        return;
    }
    /* Signed 0.01 degC as "-1.05" without float (same method as the sampler's report). */
    const int32_t t = w->temp_mean_centi;
    const char *sign = (t < 0) ? "-" : "";
    const int32_t t_mag = (t < 0) ? -t : t;
    ESP_LOGI(TAG,
             "vib_rms_mg=%" PRIu32 " max=%" PRIu32 " duty=%" PRIu32 " temp=%s%" PRId32 ".%02" PRId32 " n=%" PRIu32
             "/%" PRIu32 " windows=%" PRIu32 " drops=%" PRIu32 " led_err=%" PRIu32 " state=%s stack_free=%u",
             w->rms_mg, ws->rms_max_mg, ws->duty, sign, t_mag / CENTI_PER_DEGREE, t_mag % CENTI_PER_DEGREE, w->n_accel,
             w->n_temp, ws->windows, s_drops, s_led_err, monitor_fsm_state_name(monitor_fsm_state(&s_fsm)), stack_free);
}

/* Milliseconds since boot. T15: from the µs clock (esp_timer), no longer from the FreeRTOS tick count.
 * Light sleep stops the clocks; IDF moves esp_timer forward by the time slept (sleep_modes.c
 * esp_timer_private_set), but the RTOS tick counter is not part of that, so a tick-based clock would
 * run slow in standby: the green LED's 2 s blink and the T16 60 s idle timer would stretch. */
static uint32_t now_ms(void)
{
    return (uint32_t)(hal_time_now_us() / 1000);
}

/* Signed 0.01 degC as "-1.05" without float. */
#define CENTI_FMT "%s%" PRId32 ".%02" PRId32
#define CENTI_ARGS(c)                                                                                                  \
    ((c) < 0) ? "-" : "", (((c) < 0) ? -(c) : (c)) / CENTI_PER_DEGREE, (((c) < 0) ? -(c) : (c)) % CENTI_PER_DEGREE

/* T18: temperature thresholds relative to the ambient (see app_config.h). The rules (learn, only
 * down, plausible range) are in the hardware-free `ambient` module; here they only take effect. */
static ambient_t s_ambient;
static bool s_temp_ready; /* the temperature thresholds are set: a level can be computed */

/* Set the temperature thresholds from the ambient in use and log them. `store`: also keep the value
 * in RTC RAM for every later boot until power-off (not needed for a value that came from there). */
static void temp_thresholds_set(const char *how, bool store)
{
    const int32_t ambient = ambient_value(&s_ambient);
    if (store) {
        hal_rtcmem_ambient_set(ambient);
    }
    s_temp_ready =
        threshold_init(&s_temp, ambient + APP_TEMP_WARN_ON_DELTA, ambient + APP_TEMP_WARN_OFF_DELTA,
                       ambient + APP_TEMP_ALARM_ON_DELTA, ambient + APP_TEMP_ALARM_OFF_DELTA, APP_QUALIFY_MS);
    if (!s_temp_ready) {
        /* A typo in the APP_TEMP_*_DELTA values: say so, like the vibration thresholds do at boot. */
        ESP_LOGE(TAG, "temperature deltas out of order in app_config.h: no temperature level");
    }
    ESP_LOGI(TAG, "ambient=" CENTI_FMT " C (%s): warning " CENTI_FMT " C, alarm " CENTI_FMT " C", CENTI_ARGS(ambient),
             how, CENTI_ARGS(ambient + APP_TEMP_WARN_ON_DELTA), CENTI_ARGS(ambient + APP_TEMP_ALARM_ON_DELTA));
}

/* T09: both signals through their thresholds, one log line per level change (never per window). */
static void feed_thresholds(const analysis_result_t *w, uint32_t rate_hz)
{
    if (!s_thresholds_ok) {
        return;
    }
    /* The window's real length: 50 good samples at 1 kHz = 50 ms, 5 samples at 10 Hz = 500 ms (T15).
     * From the sample count and the rate they came at, so the qualification stays in milliseconds. */
    const uint32_t dt_ms = (w->n_accel * 1000U) / rate_hz;
    const uint32_t t = now_ms();
    /* rms_mg is unsigned; the thresholds take int32. Clamp so a crazy value cannot turn negative. */
    const int32_t vib = (w->rms_mg > (uint32_t)INT32_MAX) ? INT32_MAX : (int32_t)w->rms_mg;

    const threshold_level_t vib_from = s_vib.level;
    threshold_level_t to;
    if (threshold_feed(&s_vib, vib, dt_ms, &to)) {
        blackbox_add(s_bb, BB_EV_LEVEL, 0U, (uint16_t)to, t); /* arg 0 = vibration, aux = new level */
        ESP_LOGI(TAG, "level vib %s->%s t=%" PRIu32 " value=%" PRId32 " mg", threshold_level_name(vib_from),
                 threshold_level_name(to), t, vib);
    }

    /* No temperature in this window (BMP280 missing or failed): no time passes for it either. */
    if (w->n_temp == 0U) {
        return;
    }
    /* T18: the ambient is learned from the first windows after power-on and may only go DOWN after
     * that, and only while the temperature level is NORMAL (nothing to reset): see ambient.h. */
    const bool was_known = ambient_known(&s_ambient);
    const bool may_lower = s_temp_ready && s_temp.level == LEVEL_NORMAL;
    switch (ambient_feed(&s_ambient, w->temp_mean_centi, may_lower)) {
    case AMBIENT_MEASURED:
        temp_thresholds_set("measured", true);
        break;
    case AMBIENT_DEFAULTED:
        temp_thresholds_set("implausible, default used", true);
        break;
    case AMBIENT_LOWERED:
        temp_thresholds_set("lowered", true);
        break;
    default:
        break;
    }
    /* No temperature level until the ambient is known (the first second after power-on). */
    if (!was_known || !s_temp_ready) {
        return;
    }
    const threshold_level_t temp_from = s_temp.level;
    if (threshold_feed(&s_temp, w->temp_mean_centi, dt_ms, &to)) {
        blackbox_add(s_bb, BB_EV_LEVEL, 1U, (uint16_t)to, t); /* arg 1 = temperature */
        ESP_LOGI(TAG, "level temp %s->%s t=%" PRIu32 " value=" CENTI_FMT " C", threshold_level_name(temp_from),
                 threshold_level_name(to), t, CENTI_ARGS(w->temp_mean_centi));
    }
}

/* ---- T12: FSM + indicator (docs/fsm.md) ----------------------------------------------------------- */

static fsm_level_t s_level = FSM_LVL_NORMAL; /* worst of vib / temp, as last told to the FSM */
static uint8_t s_blue_duty;                  /* from the latest window (blue_duty_for) */
static uint32_t s_idle_t0_ms;                /* RESTART_IDLE_TIMER and every button event in STANDBY (T16) */

/* What the LED pins hold now, so a pin is written only when its level changes. */
static indicator_leds_t s_leds_out;
static bool s_leds_valid;

/* LOG_EVENT is bit 0, so it runs first (T13: the black-box write, a few RAM stores). The serial
 * line is only remembered here and printed after the LEDs are set: a log line costs milliseconds
 * (T10: LED first, then log), and that time must not sit inside the §9 press -> LED latency. */
typedef struct {
    bool pending;
    fsm_actions_t r;
    fsm_event_t ev;
    uint32_t t_ms;
} state_log_t;
static state_log_t s_state_log;

static fsm_level_t worst_level(void)
{
    const threshold_level_t w = (s_vib.level > s_temp.level) ? s_vib.level : s_temp.level;
    switch (w) {
    case LEVEL_ALARM:
        return FSM_LVL_ALARM;
    case LEVEL_WARNING:
        return FSM_LVL_WARNING;
    default:
        return FSM_LVL_NORMAL;
    }
}

static const char *level_letter(fsm_level_t l)
{
    return (l == FSM_LVL_ALARM) ? "A" : (l == FSM_LVL_WARNING) ? "W" : "N";
}

/* T16 (ADR-004, TASKS.md T16 step 1): the real deep sleep. Defined further down, after the standby code
 * it needs (bus ownership, wake mask). Never returns: the wake is a reset. */
static void enter_deep_sleep(void);

/* §7 test mode 1 (T14): a processing hang. The loop spins with interrupts ON, so the task watchdog's
 * interrupt still runs on this core and fires after 1 s, naming "control". Nothing feeds any more.
 * C11 6.8.5p6: a loop whose condition is a constant may not be assumed to end, so the compiler keeps
 * it (unlike `while (x) {}` with a non-constant x and an empty body). */
static void simulate_hang(void)
{
    ESP_LOGW(TAG, "simulated hang: spinning with interrupts on, the task watchdog should fire in 1 s");
    while (1) {
    }
}

/* §7 test mode 2 (T14): a firmware crash. abort() is the standard C way to stop with an error; ESP-IDF
 * turns it into a panic: backtrace, reboot, reset reason PANIC (4). A NULL write would crash too, but
 * it is undefined behaviour in C, and the compiler may do anything with it (even remove it). */
static void simulate_crash(void)
{
    ESP_LOGW(TAG, "simulated crash: abort()");
    abort();
}

/* ---- T15: standby (ADR-004, learner's decision A: this task owns the bus in standby) --------------- */

/* Defined further down with the other event handlers; the standby cycle produces windows too. */
static void handle_window(const analysis_result_t *w, window_stats_t *ws, uint32_t t_ms, uint32_t rate_hz);
static void fsm_event(fsm_event_t ev, uint32_t t_ms); /* T16: the idle timer feeds the FSM */

static const char *TAG_MPU6050 = "mpu6050";
static const char *TAG_BMP280 = "bmp280";
static const char *TAG_SLEEP = "sleep";

/* Both buttons wake the chip from light sleep (pull-up buttons: LOW = pressed). 1ULL: a 64-bit mask,
 * since the S3 has pins above 31. */
static const uint64_t BTN_WAKE_MASK = (1ULL << PIN_BTN_ACK) | (1ULL << PIN_BTN_MODE);

static struct {
    bool on;         /* the 10 Hz cycle runs; the sampler is parked */
    bool must_wait;  /* the last sleep was refused: block on the queue instead of spinning */
    analysis_t an;   /* 10 Hz / 500 ms, gravity estimate taken over from the sampler */
    int64_t next_us; /* the next 100 ms boundary (absolute: no drift) */
    int64_t log_us;  /* the next once-a-second line */
    int64_t wake_us; /* when the last sleep ended (-1: no sleep yet), for awake_max */
    int64_t awake_max_us;
    int32_t temp_centi;
    bool bmp_had_data;                /* T18: a real BMP280 result exists, so raw 0x80000 is data (24.15 degC) */
    uint32_t cycles, i2c_err, resync; /* per second */
    uint32_t wake_timer, wake_gpio, wake_other;    /* per second: real sleeps by wake cause */
    uint32_t skip_short, skip_pin, rejected, busy; /* per second: passes that did not sleep */
} s_sb;

static void standby_reset_counts(void)
{
    s_sb.cycles = s_sb.i2c_err = s_sb.resync = 0U;
    s_sb.wake_timer = s_sb.wake_gpio = s_sb.wake_other = 0U;
    s_sb.skip_short = s_sb.skip_pin = s_sb.rejected = s_sb.busy = 0U;
    s_sb.awake_max_us = 0;
}

static void standby_bus_fault(void)
{
    s_sb.i2c_err++;
    sampler_count_i2c_fault(); /* same counter and black-box steps as the sampler's */
}

/* SET_RATE_STANDBY. The sampler parks first (handoff), then this task, the new bus owner, puts the
 * sensors into their low-power modes and logs the read-backs (TASKS.md T15 step 1). Any failure
 * leaves the device sampling at 1 kHz: a half-asleep sensor is worse than no standby. */
static void standby_enter(void)
{
    if (s_sb.on) {
        return;
    }
    const sampler_config_t *cfg = sampler_config();
    if (cfg == NULL || !sampler_park(APP_SAMPLER_HANDOFF_TIMEOUT_MS)) {
        ESP_LOGE(TAG, "standby: the sampler did not park, staying at 1 kHz");
        return;
    }
    (void)hal_gpio_int_enable(false); /* before the MPU stops: no stray edge on the way */
    esp_err_t err = mpu6050_set_cycle_mode(cfg->mpu, MPU6050_LP_WAKE_20HZ);
    if (err != ESP_OK) {
        standby_bus_fault();
        ESP_LOGE(TAG_MPU6050, "cycle mode: %s, staying at 1 kHz", esp_err_to_name(err));
        (void)sampler_resume(APP_SAMPLER_HANDOFF_TIMEOUT_MS); /* set_active() undoes the half-way state */
        return;
    }
    mpu6050_setup_t su;
    if (mpu6050_read_setup(cfg->mpu, &su) == ESP_OK) {
        ESP_LOGI(TAG_MPU6050, "pwr_mgmt_1=0x%02x pwr_mgmt_2=0x%02x int_enable=0x%02x", su.pwr_mgmt_1, su.pwr_mgmt_2,
                 su.int_enable);
    }
    if (cfg->bmp != HAL_I2C_DEV_INVALID) {
        /* normal -> sleep -> forced (the datasheet has no direct arrow). The first forced conversion
         * starts here, so the first standby cycle already has a fresh temperature. */
        uint8_t ctrl_meas = 0U;
        err = bmp280_set_mode(cfg->bmp, BMP280_MODE_SLEEP, &ctrl_meas);
        if (err == ESP_OK) {
            err = bmp280_set_mode(cfg->bmp, BMP280_MODE_FORCED, &ctrl_meas);
        }
        if (err != ESP_OK) {
            standby_bus_fault();
        }
        ESP_LOGI(TAG_BMP280, "mode=forced ctrl_meas=0x%02x err=%s", ctrl_meas, esp_err_to_name(err));
    }
    sampler_copy_analysis(&s_sb.an);
    analysis_set_rate(&s_sb.an, APP_STANDBY_RATE_HZ, APP_STANDBY_WINDOW_MS);
    const int64_t now = hal_time_now_us();
    s_sb.next_us = now + APP_STANDBY_PERIOD_US;
    s_sb.log_us = now + APP_STANDBY_LOG_PERIOD_US;
    s_sb.wake_us = -1;
    s_sb.must_wait = false;
    standby_reset_counts();
    s_sb.on = true;
}

/* SET_RATE_ACTIVE (MODE short, or a WARNING/ALARM level in standby). Hand the bus back; the sampler,
 * the new owner, sets the sensors to their 1 kHz modes. From now on this task does not sleep. */
static void standby_leave(void)
{
    if (!s_sb.on) {
        return;
    }
    s_sb.on = false;
    const int64_t t0 = hal_time_now_us();
    const bool ok = sampler_resume(APP_SAMPLER_HANDOFF_TIMEOUT_MS);
    ESP_LOGI(TAG, "standby: left, sampler resumed %s in %" PRId64 " us", ok ? "ok" : "WITH AN ERROR",
             hal_time_now_us() - t0);
}

/* One 100 ms standby sample (TASKS.md T15 step 2). The BMP280 conversion was started one cycle ago
 * and finished during the sleep (6.4 ms max), so it is read at once and the next one is started:
 * nothing here waits for a conversion. */
static void standby_cycle(window_stats_t *ws, uint32_t t_ms)
{
    const sampler_config_t *cfg = sampler_config();
    if (cfg->bmp != HAL_I2C_DEV_INVALID) {
        int32_t adc_t = 0;
        esp_err_t terr = bmp280_read_raw_temp(cfg->bmp, &adc_t);
        /* T18: 0x80000 is a real reading (24.15 degC) once any result exists; see sampler_task.c. */
        if (terr == BMP280_ERR_NO_DATA && s_sb.bmp_had_data) {
            terr = ESP_OK;
        }
        if (terr == ESP_OK) {
            s_sb.bmp_had_data = true;
            s_sb.temp_centi = bmp280_calc_temp_centi(&cfg->calib, adc_t);
            analysis_feed_temp(&s_sb.an, s_sb.temp_centi);
        } else if (terr != BMP280_ERR_NO_DATA) {
            standby_bus_fault();
        }
        uint8_t ctrl_meas = 0U;
        if (bmp280_set_mode(cfg->bmp, BMP280_MODE_FORCED, &ctrl_meas) != ESP_OK) {
            standby_bus_fault();
        }
    }
    int16_t x = 0;
    int16_t y = 0;
    int16_t z = 0;
    if (mpu6050_read_accel(cfg->mpu, &x, &y, &z) == ESP_OK) {
        analysis_feed_accel(&s_sb.an, (int32_t)x - APP_MPU_OFFSET_X, (int32_t)y - APP_MPU_OFFSET_Y,
                            (int32_t)z - APP_MPU_OFFSET_Z);
    } else {
        standby_bus_fault();
    }
    s_sb.cycles++;
    analysis_result_t res;
    if (analysis_window_ready(&s_sb.an, &res)) {
        handle_window(&res, ws, t_ms, APP_STANDBY_RATE_HZ); /* may change the state, even leave standby */
    }
}

/* Every pass while in standby: the sample when its 100 ms boundary has come, the once-a-second line. */
static void standby_tick(window_stats_t *ws, uint32_t t_ms)
{
    const int64_t now = hal_time_now_us();
    if (now >= s_sb.next_us) {
        standby_cycle(ws, t_ms);
        s_sb.next_us += APP_STANDBY_PERIOD_US;
        if (now >= s_sb.next_us) { /* more than a whole period behind: restart the grid, count it */
            s_sb.next_us = now + APP_STANDBY_PERIOD_US;
            s_sb.resync++;
        }
    }
    if (s_sb.on && now >= s_sb.log_us) {
        s_sb.log_us += APP_STANDBY_LOG_PERIOD_US;
        ESP_LOGI(TAG,
                 "standby: cycles/s=%" PRIu32 " i2c_err=%" PRIu32 " resync=%" PRIu32 " awake_max_us=%" PRId64
                 " temp=" CENTI_FMT " | sleep: TIMER=%" PRIu32 " GPIO=%" PRIu32 " other=%" PRIu32 " skip_short=%" PRIu32
                 " skip_pin=%" PRIu32 " busy=%" PRIu32 " rejected=%" PRIu32,
                 s_sb.cycles, s_sb.i2c_err, s_sb.resync, s_sb.awake_max_us, CENTI_ARGS(s_sb.temp_centi),
                 s_sb.wake_timer, s_sb.wake_gpio, s_sb.wake_other, s_sb.skip_short, s_sb.skip_pin, s_sb.busy,
                 s_sb.rejected);
        standby_reset_counts();
    }
}

/* T16 step 3: 60 s without an event in STANDBY → IDLE_TIMEOUT → SLEEP. Not while a press is being
 * decoded or a dump is printing: those are "something happening". Called every standby pass. */
static void standby_idle_check(uint32_t t_ms)
{
    if (!s_sb.on || (t_ms - s_idle_t0_ms) < APP_IDLE_TIMEOUT_MS || !buttons_idle() || s_dump.active) {
        return;
    }
    fsm_event((fsm_event_t){.type = FSM_EV_IDLE_TIMEOUT, .level = FSM_LVL_NORMAL}, t_ms);
}

static void enter_deep_sleep(void)
{
    /* 1. Sensors to sleep. In STANDBY this task owns the bus; from active mode (MODE hold in NORMAL)
     *    the sampler is parked first, so the bus still has one user at a time (T15 decision A). */
    const sampler_config_t *cfg = sampler_config();
    const bool own_bus = s_sb.on || (cfg != NULL && sampler_park(APP_SAMPLER_HANDOFF_TIMEOUT_MS));
    if (own_bus && cfg != NULL) {
        (void)hal_gpio_int_enable(false);
        esp_err_t err = mpu6050_sleep(cfg->mpu);
        if (err != ESP_OK) {
            standby_bus_fault();
        }
        if (cfg->bmp != HAL_I2C_DEV_INVALID) {
            uint8_t ctrl_meas = 0U;
            err = bmp280_set_mode(cfg->bmp, BMP280_MODE_SLEEP, &ctrl_meas);
            if (err != ESP_OK) {
                standby_bus_fault();
            }
        }
    } else {
        ESP_LOGW(TAG, "deep sleep: sensors not put to sleep (no bus)");
    }

    /* 2. LEDs off: the operator sees "asleep" while still holding the button. */
    (void)hal_gpio_led_set(PIN_LED_GREEN, false);
    (void)hal_gpio_led_set(PIN_LED_YELLOW, false);
    (void)hal_gpio_led_set(PIN_LED_RED, false);
    (void)hal_ledc_set_duty(0U);

    /* 3. Wait until both buttons are released (ADR-004). */
    for (;;) {
        bool ack_high = false;
        bool mode_high = false;
        hal_gpio_button_read_both(PIN_BTN_ACK, PIN_BTN_MODE, &ack_high, &mode_high);
        if (ack_high && mode_high) {
            break; /* pull-up buttons: HIGH = released */
        }
        (void)hal_wdt_feed(); /* waiting IS this loop's job; a hold can last many seconds (T14) */
        vTaskDelay(pdMS_TO_TICKS(APP_CONTROL_LOOP_MS));
    }

    /* 4. Count the cycle in the black-box header (CRC-covered, survives the sleep, §8), log it. */
    blackbox_sleep_cycle_inc(s_bb);
    const uint32_t cycles = blackbox_sleep_cycles(s_bb);
    const uint32_t t = now_ms();
    blackbox_add(s_bb, BB_EV_SLEEP, 0U, (uint16_t)cycles, t);
    ESP_LOGI(TAG, "SLEEP cycle=%" PRIu32 " t=%" PRIu32, cycles, t);

    /* 5. Arm EXT1 on both buttons and sleep. IDF flushes the UART first. */
    hal_sleep_deep(BTN_WAKE_MASK);
}

/* End of a standby pass: light-sleep until the next 100 ms boundary, unless something is still going on.
 * Light sleep pauses the 1 kHz button tick, so the decoder must be idle (a 300 ms double-press window
 * would otherwise only count the awake milliseconds), and nothing may be queued or waiting to print. */
static void standby_sleep(void)
{
    s_sb.must_wait = false;
    if (uxQueueMessagesWaiting(s_evt_q) > 0U) {
        return; /* handle it first; the next pass comes at once */
    }
    if (!buttons_idle() || s_dump.active || s_state_log.pending) {
        s_sb.busy++;
        s_sb.must_wait = true;
        return;
    }
    const int64_t t_sleep = hal_time_now_us();
    if (s_sb.wake_us >= 0 && (t_sleep - s_sb.wake_us) > s_sb.awake_max_us) {
        s_sb.awake_max_us = t_sleep - s_sb.wake_us;
    }
    const uint32_t r = hal_sleep_light_until(s_sb.next_us, BTN_WAKE_MASK);
    if ((r & (HAL_WAKE_TIMER | HAL_WAKE_GPIO | HAL_WAKE_OTHER)) != 0U) {
        s_sb.wake_us = hal_time_now_us();
    }
    if ((r & HAL_WAKE_TIMER) != 0U) {
        s_sb.wake_timer++;
    }
    if ((r & HAL_WAKE_GPIO) != 0U) {
        s_sb.wake_gpio++;
        ESP_LOGI(TAG_SLEEP, "wake=GPIO t=%" PRIu32, now_ms()); /* fits the UART FIFO: does not block */
    }
    if ((r & HAL_WAKE_OTHER) != 0U) {
        s_sb.wake_other++;
    }
    if ((r & HAL_SLEEP_SKIPPED_SHORT) != 0U) {
        s_sb.skip_short++; /* the boundary is (nearly) here: the next pass samples at once */
    }
    if ((r & HAL_SLEEP_SKIPPED_PIN) != 0U) {
        s_sb.skip_pin++;
        s_sb.must_wait = true; /* a button is held: let the tick debounce it */
    }
    if ((r & HAL_SLEEP_REJECTED) != 0U) {
        s_sb.rejected++;
        s_sb.must_wait = true;
    }
}

/* How long the next queue wait may block in standby: 0 after a real sleep (the boundary has come, or
 * a button woke us), otherwise up to the boundary, at most one normal loop period. */
static TickType_t standby_wait_ticks(void)
{
    if (!s_sb.must_wait) {
        return 0;
    }
    const int64_t rest_us = s_sb.next_us - hal_time_now_us();
    if (rest_us <= 0) {
        return 0;
    }
    int64_t ms = (rest_us + 999) / 1000;
    if (ms > (int64_t)APP_CONTROL_LOOP_MS) {
        ms = APP_CONTROL_LOOP_MS;
    }
    return pdMS_TO_TICKS((uint32_t)ms);
}

/* The ONLY place that turns FSM actions into effects (TASKS.md T12 step 4). Bits run from bit 0
 * upwards, which is the order monitor_fsm.h defines. Actions whose real code comes later only log. */
static void apply(fsm_actions_t r, fsm_event_t ev, uint32_t t_ms)
{
    for (uint32_t bit = 1U; bit != 0U && bit <= FSM_ACT_ENTER_DEEP_SLEEP; bit <<= 1) {
        if ((r.actions & bit) == 0U) {
            continue;
        }
        switch ((fsm_action_t)bit) {
        case FSM_ACT_LOG_EVENT:
            /* A few RAM stores + the CRC over 528 bytes: microseconds, so it may sit inside the
             * latency. Only the serial line waits until after the LEDs. */
            blackbox_add(s_bb, BB_EV_STATE, (uint8_t)r.to, (uint16_t)r.from, t_ms);
            s_state_log = (state_log_t){.pending = true, .r = r, .ev = ev, .t_ms = t_ms};
            break;
        case FSM_ACT_SET_RATE_ACTIVE:
            standby_leave(); /* no-op when already active (e.g. at BOOT) */
            break;
        case FSM_ACT_SET_RATE_STANDBY:
            standby_enter();
            break;
        case FSM_ACT_RESTART_IDLE_TIMER:
            s_idle_t0_ms = t_ms;
            break;
        case FSM_ACT_DUMP_BLACKBOX:
            if (s_bb == NULL || s_bb->store == NULL) {
                ESP_LOGW(TAG, "black box: not available (open refused the buffer)");
            } else if (!s_dump.active) { /* a double press during a dump does not restart it */
                s_dump.copy = *s_bb->store;
                s_dump.view.store = &s_dump.copy;
                s_dump.next = 0U;
                s_dump.passes = 0U;
                s_dump.max_part_us = 0;
                s_dump.t0_us = hal_time_now_us();
                s_dump.active = true; /* the header line comes with the first part, after the LEDs */
            }
            break;
        case FSM_ACT_SIMULATE_HANG:
            simulate_hang();
            break;
        case FSM_ACT_SIMULATE_CRASH:
            simulate_crash();
            break;
        case FSM_ACT_ENTER_DEEP_SLEEP:
            if (s_state_log.pending) { /* print the SLEEP line before we stop */
                ESP_LOGI(TAG, "state %s->%s ev=%s t=%" PRIu32, monitor_fsm_state_name(r.from),
                         monitor_fsm_state_name(r.to), monitor_fsm_event_name(ev.type), t_ms);
                s_state_log.pending = false;
            }
            enter_deep_sleep();
            break;
        default:
            break;
        }
    }
}

static void fsm_event(fsm_event_t ev, uint32_t t_ms)
{
    apply(monitor_fsm_handle(&s_fsm, ev), ev, t_ms);
}

/* indicator -> pins. Called every loop pass (event or 10 ms timeout). Writes only what changed:
 * a GPIO write is cheap, but LEDC is not (T09 read_max investigation), and the blue duty changes
 * at most once per window. */
static void refresh_leds(uint32_t t_ms)
{
    const indicator_overlay_t ovl = {.chord_held_ms = buttons_chord_held_ms()};
    const indicator_leds_t l = indicator_update(&s_ind, monitor_fsm_state(&s_fsm), t_ms, s_blue_duty, ovl);
    if (!s_leds_valid || l.green != s_leds_out.green) {
        s_led_err += (hal_gpio_led_set(PIN_LED_GREEN, l.green) != ESP_OK);
    }
    if (!s_leds_valid || l.yellow != s_leds_out.yellow) {
        s_led_err += (hal_gpio_led_set(PIN_LED_YELLOW, l.yellow) != ESP_OK);
    }
    if (!s_leds_valid || l.red != s_leds_out.red) {
        s_led_err += (hal_gpio_led_set(PIN_LED_RED, l.red) != ESP_OK);
    }
    if (!s_leds_valid || l.blue_duty != s_leds_out.blue_duty) {
        s_led_err += (hal_ledc_set_duty(l.blue_duty) != ESP_OK);
    }
    s_leds_out = l;
    s_leds_valid = true;
}

static void print_state_log(void)
{
    if (!s_state_log.pending) {
        return;
    }
    const state_log_t *sl = &s_state_log;
    if (sl->ev.type == FSM_EV_LEVEL_CHANGED) {
        ESP_LOGI(TAG, "state %s->%s ev=LEVEL_CHANGED(%s) t=%" PRIu32, monitor_fsm_state_name(sl->r.from),
                 monitor_fsm_state_name(sl->r.to), level_letter(sl->ev.level), sl->t_ms);
    } else {
        ESP_LOGI(TAG, "state %s->%s ev=%s t=%" PRIu32, monitor_fsm_state_name(sl->r.from),
                 monitor_fsm_state_name(sl->r.to), monitor_fsm_event_name(sl->ev.type), sl->t_ms);
    }
    s_state_log.pending = false;
}

/* Button event -> FSM event. MODE_PRESS has no FSM meaning (docs/fsm.md): press feedback only. */
static bool fsm_event_for(btn_event_type_t type, fsm_event_type_t *out)
{
    switch (type) {
    case BTN_ACK_PRESS:
        *out = FSM_EV_ACK_PRESS;
        return true;
    case BTN_MODE_SHORT:
        *out = FSM_EV_MODE_SHORT;
        return true;
    case BTN_MODE_DOUBLE:
        *out = FSM_EV_MODE_DOUBLE;
        return true;
    case BTN_MODE_LONG:
        *out = FSM_EV_MODE_LONG;
        return true;
    case BTN_CHORD_HANG:
        *out = FSM_EV_CHORD_HANG;
        return true;
    case BTN_CHORD_CRASH:
        *out = FSM_EV_CHORD_CRASH;
        return true;
    default:
        return false;
    }
}

/* One button event. Order for §9: FSM + actions, LEDs, read the clock, THEN log.
 * lat_us = first contact -> LED pins set (debounce + tick + queue + this task + FSM + indicator). */
static void handle_button(const app_btn_evt_t *b, uint32_t t_ms)
{
    const btn_event_type_t type = b->ev.type;
    const bool press = (type == BTN_ACK_PRESS || type == BTN_MODE_PRESS);
    const fsm_state_t before = monitor_fsm_state(&s_fsm);

    /* Every button event, also the ones the FSM ignores (docs/fsm.md): arg = btn_event_type_t. */
    blackbox_add(s_bb, BB_EV_BUTTON, (uint8_t)type, 0U, t_ms);
    if (s_sb.on) {
        s_idle_t0_ms = t_ms; /* T16: any button event is "something happens" (§8) */
    }
    if (press) {
        indicator_note_press(&s_ind, t_ms); /* green restarts its ON phase: the visible reaction */
    }
    fsm_event_type_t fe;
    if (fsm_event_for(type, &fe)) {
        fsm_event((fsm_event_t){.type = fe, .level = FSM_LVL_NORMAL}, t_ms);
    }
    refresh_leds(t_ms);
    const int64_t t_led_us = hal_time_now_us();

    if (press) {
        ESP_LOGI(TAG, "btn %s t=%" PRIu32 " state=%s->%s lat_us=%" PRId64 " isr_us=%" PRId64,
                 button_decoder_event_name(type), t_ms, monitor_fsm_state_name(before),
                 monitor_fsm_state_name(monitor_fsm_state(&s_fsm)), t_led_us - b->t_edge_us,
                 b->t_isr_us - b->t_edge_us);
    } else {
        ESP_LOGI(TAG, "btn %s t=%" PRIu32, button_decoder_event_name(type), t_ms);
    }
}

/* The fault kinds of main/events.h in words, for the log line and the dump. */
static const char *fault_name(uint8_t kind)
{
    switch (kind) {
    case APP_FAULT_I2C:
        return "i2c";
    case APP_FAULT_MPU_INIT:
        return "mpu6050 not started";
    case APP_FAULT_BMP_INIT:
        return "bmp280 not started";
    default:
        return "?";
    }
}

/* What a record's arg means, in words, for the dump. Only the black box stores numbers. */
static const char *record_detail(const bb_record_t *r)
{
    switch (r->type) {
    case BB_EV_RESET:
        return hal_sys_reset_reason_name(r->arg);
    case BB_EV_STATE:
        return monitor_fsm_state_name((fsm_state_t)r->arg);
    case BB_EV_BUTTON:
        return button_decoder_event_name((btn_event_type_t)r->arg);
    case BB_EV_LEVEL:
        return (r->arg == 0U) ? "vib" : "temp";
    case BB_EV_I2C_FAULT:
        return fault_name(r->arg);
    default:
        return "";
    }
}

/* blackbox_dump() calls this once per record, oldest first. Format from TASKS.md T13 step 4,
 * plus the arg in words in brackets. */
static void dump_line(void *ctx, uint16_t i, uint32_t boot, const bb_record_t *r)
{
    (void)ctx;
    ESP_LOGI(TAG, "#%u boot=%" PRIu32 " t=%" PRIu32 " %s %u %u (%s)", (unsigned)i, boot, r->t_ms,
             blackbox_type_name(r->type), (unsigned)r->arg, (unsigned)r->aux, record_detail(r));
}

/* MODE double press: up to APP_BB_DUMP_LINES_PER_PASS lines per loop pass, after the LEDs and the
 * state line, so no press -> LED path waits for a whole dump. One line is ~5.5 ms on the UART console:
 * 64 lines in one go (~350 ms) would nearly fill the 8-slot queue and freeze the LEDs; 2 lines (~12 ms)
 * keep even a press that arrives mid-dump inside the §9 20 ms. The header line gets a pass of its own. */
static void dump_blackbox(void)
{
    if (!s_dump.active) {
        return;
    }
    const int64_t t0 = hal_time_now_us();
    if (s_dump.passes == 0U) {
        /* The header is a pass of its own: header + 2 lines measured 15.6 ms, which would break the
         * 20 ms budget for a press that waits behind it (7 ms debounce + 15.6 ms). */
        ESP_LOGI(TAG, "black box: %u entries, boot=%" PRIu32 ", sleep_cycles=%" PRIu32 ", oldest first",
                 (unsigned)blackbox_count(&s_dump.view), blackbox_boot(&s_dump.view),
                 blackbox_sleep_cycles(&s_dump.view));
        s_dump.passes++;
        const int64_t header_us = hal_time_now_us() - t0;
        if (header_us > s_dump.max_part_us) {
            s_dump.max_part_us = header_us;
        }
        return;
    }
    s_dump.next = blackbox_dump_part(&s_dump.view, s_dump.next, APP_BB_DUMP_LINES_PER_PASS, dump_line, NULL);
    s_dump.passes++;
    const int64_t part_us = hal_time_now_us() - t0;
    if (part_us > s_dump.max_part_us) {
        s_dump.max_part_us = part_us;
    }
    if (s_dump.next >= blackbox_count(&s_dump.view)) {
        s_dump.active = false;
        ESP_LOGI(TAG, "black box: end, %u passes, longest pass %" PRId64 " us, total %" PRId64 " us",
                 (unsigned)s_dump.passes, s_dump.max_part_us, hal_time_now_us() - s_dump.t0_us);
    }
}

static void handle_fault(const app_fault_evt_t *f, uint32_t t_ms)
{
    /* aux is 16 bits: a count above 65535 is stored as 65535 ("at least"). */
    const uint16_t aux = (f->count > UINT16_MAX) ? UINT16_MAX : (uint16_t)f->count;
    blackbox_add(s_bb, BB_EV_I2C_FAULT, (uint8_t)f->kind, aux, t_ms);
    ESP_LOGW(TAG, "fault %s count=%" PRIu32 " t=%" PRIu32, fault_name((uint8_t)f->kind), f->count, t_ms);
}

static void handle_window(const analysis_result_t *w, window_stats_t *ws, uint32_t t_ms, uint32_t rate_hz)
{
    ws->windows++;
    ws->last = *w;
    if (w->rms_mg > ws->rms_max_mg) {
        ws->rms_max_mg = w->rms_mg;
    }
    feed_thresholds(w, rate_hz);
    const fsm_level_t lvl = worst_level();
    if (lvl != s_level) {
        s_level = lvl;
        fsm_event((fsm_event_t){.type = FSM_EV_LEVEL_CHANGED, .level = lvl}, t_ms);
    }
    /* T08 step 4: every window (20 Hz), so the LED follows the vibration within 50 ms. */
    s_blue_duty = (uint8_t)blue_duty_for(w->rms_mg);
    ws->duty = s_blue_duty;
}

static void control_task(void *arg)
{
    (void)arg;
    window_stats_t ws = {0};

    s_thresholds_ok = threshold_init(&s_vib, APP_VIB_WARN_ON_MG, APP_VIB_WARN_OFF_MG, APP_VIB_ALARM_ON_MG,
                                     APP_VIB_ALARM_OFF_MG, APP_QUALIFY_MS);
    if (!s_thresholds_ok) {
        /* A typo in app_config.h: say so loudly at boot instead of silently never alarming. */
        ESP_LOGE(TAG, "thresholds out of order in app_config.h: no levels");
    }
    /* T18: after a reset, crash or deep-sleep wake the ambient from power-on is still in RTC RAM;
     * after a power-on it is learned from the first second of readings (ambient_feed). */
    const ambient_cfg_t acfg = {
        .min_centi = APP_TEMP_AMBIENT_MIN_CENTI,
        .max_centi = APP_TEMP_AMBIENT_MAX_CENTI,
        .default_centi = APP_TEMP_AMBIENT_DEFAULT_CENTI,
        .learn_windows = APP_TEMP_AMBIENT_LEARN_WINDOWS,
        .step_centi = APP_TEMP_AMBIENT_STEP_CENTI,
    };
    if (!ambient_init(&s_ambient, &acfg)) {
        ESP_LOGE(TAG, "ambient settings out of order in app_config.h");
    }
    int32_t kept = 0;
    if (hal_rtcmem_ambient_get(&kept) && ambient_restore(&s_ambient, kept)) {
        temp_thresholds_set("kept from power-on", false);
    }

    const indicator_cfg_t icfg = {.hang_ms = APP_BTN_HANG_MS, .crash_ms = APP_BTN_CRASH_MS};
    indicator_init(&s_ind, &icfg);
    /* T14 (§5): after a fault reset the red LED shows the reason as flashes, once, before normal red.
     * Power-on, RST, esp_restart() and deep-sleep wake show nothing (hal_sys_reset_was_fault). */
    const hal_reset_reason_t reset = hal_sys_reset_reason();
    if (hal_sys_reset_was_fault(reset.code)) {
        indicator_start_reset_code(&s_ind, (uint8_t)reset.code, now_ms());
        ESP_LOGW(TAG, "reset code: %d red flashes (%s)", reset.code, reset.name);
    }
    monitor_fsm_init(&s_fsm);
    /* T16: after a deep-sleep wake the FSM starts in STANDBY (WAKE), otherwise in NORMAL (BOOT).
     * WAKE enters STANDBY, which parks the sampler: wait until it has brought the sensors up. */
    if (reset.code == HAL_RESET_DEEPSLEEP) {
        if (!sampler_wait_ready(APP_SAMPLER_READY_TIMEOUT_MS)) {
            ESP_LOGW(TAG, "wake: sampler not ready, standby will stay at 1 kHz");
        }
        fsm_event((fsm_event_t){.type = FSM_EV_WAKE, .level = FSM_LVL_NORMAL}, now_ms());
    } else {
        fsm_event((fsm_event_t){.type = FSM_EV_BOOT, .level = FSM_LVL_NORMAL}, now_ms());
    }

    /* T14 (ADR-003): watched from here on. Not fatal on failure, only logged (same as the sampler). */
    const esp_err_t wdt_err = hal_wdt_subscribe_self();
    if (wdt_err != ESP_OK) {
        ESP_LOGE(TAG, "watchdog subscribe: %s", esp_err_to_name(wdt_err));
    }

    while (1) {
        app_evt_t evt;
        /* Active: 10 ms timeout, so with no event the pass still refreshes the LED patterns below.
         * Standby (T15): usually no wait at all, because the sleep at the end of the pass is the wait. */
        const TickType_t wait = s_sb.on ? standby_wait_ticks() : pdMS_TO_TICKS(APP_CONTROL_LOOP_MS);
        const bool got = (xQueueReceive(s_evt_q, &evt, wait) == pdTRUE);
        const uint32_t t = now_ms();

        if (got && evt.type == EVT_BUTTON) {
            handle_button(&evt.button, t); /* sets the LEDs itself, before its log line */
        } else if (got && evt.type == EVT_WINDOW) {
            handle_window(&evt.window, &ws, t, APP_SAMPLE_RATE_HZ);
        } else if (got && evt.type == EVT_FAULT) {
            handle_fault(&evt.fault, t);
        }
        if (s_sb.on) {
            standby_tick(&ws, t);  /* the 100 ms sample, when due */
            standby_idle_check(t); /* T16: 60 s without an event → deep sleep (never returns) */
        }
        refresh_leds(t); /* writes only pins that change, so after handle_button() it costs nothing */
        print_state_log();
        dump_blackbox();
        /* T14: one feed per completed pass: event handled (or 10 ms timeout), LEDs refreshed, logs out.
         * A pass that never finishes (the T14 hang, or a log call that blocks) never feeds. */
        (void)hal_wdt_feed();

        if (ws.windows >= APP_CONTROL_LOG_EVERY_WINDOWS) {
            /* Counting windows, not reading a clock: 20 windows = 1000 samples = 1 s of MPU time
             * (in standby 20 windows of 500 ms = 10 s). */
            log_windows(&ws);
            log_tick_stats();
            ws = (window_stats_t){0};
        }
        if (s_sb.on) {
            standby_sleep(); /* T15: the CPU sleeps here until the next 100 ms boundary or a button */
        }
    }
}

bool control_task_start(blackbox_t *bb)
{
    s_bb = bb; /* before the task exists, so the task never sees NULL */
    s_evt_q = xQueueCreateStatic(APP_CONTROL_QUEUE_LEN, sizeof(app_evt_t), s_evt_storage, &s_evt_qbuf);
    /* Stack and TCB allocated once at boot, never in the loop (§9). */
    const BaseType_t created = xTaskCreatePinnedToCore(control_task, APP_CONTROL_TASK_NAME, APP_CONTROL_STACK_BYTES,
                                                       NULL, APP_CONTROL_PRIO, &s_task, APP_CONTROL_CORE);
    return created == pdPASS;
}

bool control_post(const app_evt_t *evt)
{
    /* Timeout 0: the caller is the 1 kHz sampler; waiting for room would stall the next sample. */
    if (s_evt_q == NULL || xQueueSend(s_evt_q, evt, 0) != pdTRUE) {
        /* One writer at a time, so ++ needs no lock: the sampler task posts, and the control task
         * itself only while the sampler is parked (standby_bus_fault() -> sampler_count_i2c_fault()). */
        s_drops++;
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
