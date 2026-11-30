/*
 * Equipment Health Monitor.
 * T02: logs the IDF version, why the chip started (§6) and the free heap (§9),
 *      then repeats uptime and heap every APP_STATUS_LOG_PERIOD_MS.
 * T03: sets up the four LEDs, all dark (blue on LEDC PWM at duty 0). Patterns come with the indicator (T12).
 * T04: starts the shared I2C bus (§1) and scans it for devices at boot.
 *      Both sensors are registered with the HAL, so a missing one counts as an I2C error.
 *      If the scan stops on a bus fault, the bus is reset once.
 *      T04 also rescanned every 5 s; that bring-up rescan ended in T05: 112 probes keep the bus busy for
 *      milliseconds, and from T05 on a task reads the bus every few ms.
 * T05: at boot the bmp280 driver identifies and resets the temperature sensor and reads its
 *      calibration, which is logged. A missing sensor is logged and the firmware runs on without temperature.
 *      It then configures the sensor for its highest temperature rate (normal mode) and logs the two
 *      configuration registers as read back from the chip.
 *      If all of that worked, a TEMPORARY task (temp_rate_task) reads the raw temperature every
 *      APP_TEMP_TASK_PERIOD_MS and once a second logs the temperature and how many reads worked.
 *      The T07 sampler task replaces it.
 * T06: at boot the mpu6050 driver identifies, resets and wakes the accelerometer, then sets it up
 *      for 1 kHz at +-2 g; the four setup registers are logged as read back from the chip.
 *      (The T04 bring-up WHO_AM_I read in i2c_check() went into the driver.)
 *      TEMPORARY (step 3): if that worked, the app_main loop polls the accelerometer every
 *      APP_MPU_POLL_PERIOD_MS and logs x, y, z raw, then corrected by this chip's measured offsets
 *      (APP_MPU_OFFSET_*), and the magnitude in g of the corrected values. T07's interrupt-driven
 *      sampler replaces this.
 * T07: the MPU-6050 INT pin signals data-ready (latched, cleared by any read). The sampler task
 *      (main/sampler_task.c, core 1) is woken by that edge, reads every sample, reads the BMP280 every
 *      6th sample and logs loss and timing counters once a second. It replaced temp_rate_task and
 *      the 10 Hz poll, and is the only user of the I2C bus after boot.
 * T08: the sampler feeds every sample (offset-corrected) and every temperature into `analysis`
 *      (gravity removal, 50 ms window RMS, temperature mean) and sends each window result as
 *      EVT_WINDOW to the control task (main/control_task.c, core 0), which logs one summary per second
 *      and sets the blue LED's duty from every window: max(0, rms_mg - 10) × 255 / 390, at most 255
 *      (10 mg noise floor, user's decision: duty 3 from the sensor noise was faintly visible at rest).
 * T09: the control task runs each window through a threshold per signal (hysteresis + > 200 ms
 *      qualification, analysis/threshold.h) and logs every level change: `level vib NORMAL->ALARM t=<ms>`.
 * T10: a 1 kHz gptimer tick (main/buttons.c, core 0) samples both buttons into the button_decoder and
 *      sends each event to the control task, which logs it with its latency and toggles the green LED
 *      on every press edge (temporary feedback until T12).
 * T12: the control task runs the device FSM (monitor_fsm, docs/fsm.md): window levels and button
 *      events in, actions out through apply(); `indicator` turns the state + time into the four LED
 *      levels every loop pass (10 ms). Logs `state A->B ev=...` and, per press, `lat_us` = contact -> LED.
 * T13: at boot the black box (components/blackbox, 64 events in RTC_NOINIT memory from hal_rtcmem) is
 *      opened and checked (magic, CRC, indices): `blackbox: RESTORED ...` or `blackbox: FRESH (<reason>)`.
 *      Its first entry of every boot is RESET(reset reason), §6.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"

#include "app_config.h"
#include "board_pins.h"
#include "blackbox.h"
#include "bmp280.h"
#include "buttons.h"
#include "control_task.h"
#include "mpu6050.h"
#include "sampler_task.h"
#include "hal_gpio.h"
#include "hal_i2c.h"
#include "hal_ledc.h"
#include "hal_rtcmem.h"
#include "hal_sleep.h"
#include "hal_sys.h"
#include "hal_time.h"

/* Microseconds per second, to turn the µs clock into whole seconds of uptime. */
#define US_PER_S 1000000
/* Microseconds per millisecond, to turn the µs clock into ms for the LED timing. */
#define US_PER_MS 1000
static const char *TAG_BOOT = "boot";
static const char *TAG_STATUS = "status";
static const char *TAG_I2C = "i2c";
static const char *TAG_BMP280 = "bmp280";
static const char *TAG_MPU6050 = "mpu6050";
static const char *TAG_BLACKBOX = "blackbox";

/* The black-box handle. Only a pointer into RTC memory: the log itself survives the reset, this
 * pointer does not and is set again by blackbox_open() at every boot. One writer at a time
 * (ADR-002): app_main until the control task starts, then only the control task (T13 checkpoint 5). */
static blackbox_t s_bb;

/* The two sensors' HAL indices, filled in at boot. File-scope so the ID reads (and later the
 * sensor drivers) can use them. Start as HAL_I2C_DEV_INVALID, not the zero a static would get:
 * index 0 is the MPU-6050, so an index used before registration would silently talk to it.
 * HAL_I2C_DEV_INVALID makes that mistake return ESP_ERR_INVALID_ARG instead. */
static hal_i2c_dev_t s_dev_mpu6050 = HAL_I2C_DEV_INVALID;
static hal_i2c_dev_t s_dev_bmp280 = HAL_I2C_DEV_INVALID;

/* The BMP280's calibration, needed for every temperature conversion. Written once by
 * bmp280_bringup() and handed to the sampler task at its start (a copy), never changed after. */
static bmp280_calib_t s_bmp280_calib;

/* Ms since boot on the FreeRTOS tick (1 tick = 1 ms): the same clock the control task stamps its
 * black-box records with, so the t= values of one boot can be compared. */
static uint32_t tick_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

/* T14: "sampler,control" -> APP_CULPRIT_BIT_SAMPLER | APP_CULPRIT_BIT_CONTROL. The text is cut in place
 * at each ',' (it is our own copy). An unknown name sets APP_CULPRIT_BIT_OTHER, so a culprit is never
 * silently lost from the record even if it is a task added later. */
static uint16_t culprit_bits(char *names)
{
    uint16_t bits = 0U;
    char *p = names;
    while (*p != '\0') {
        char *comma = strchr(p, ',');
        if (comma != NULL) {
            *comma = '\0';
        }
        if (strcmp(p, APP_SAMPLER_TASK_NAME) == 0) {
            bits |= APP_CULPRIT_BIT_SAMPLER;
        } else if (strcmp(p, APP_CONTROL_TASK_NAME) == 0) {
            bits |= APP_CULPRIT_BIT_CONTROL;
        } else {
            bits |= APP_CULPRIT_BIT_OTHER;
        }
        if (comma == NULL) {
            break;
        }
        *comma = ','; /* put it back: the log line below prints the whole text */
        p = comma + 1;
    }
    return bits;
}

/* §6: open the log that survived the reset (or start it fresh), then make the reset reason its first
 * entry of this boot. Runs before any task that could add events, so nothing else writes yet. */
static void blackbox_start(const hal_reset_reason_t *reset)
{
    size_t len = 0;
    void *buf = hal_rtcmem_blackbox(&len);
    bb_why_t why = BB_WHY_NONE;

    if (blackbox_open(&s_bb, buf, len, &why) == BB_RESTORED) {
        ESP_LOGI(TAG_BLACKBOX, "RESTORED count=%u boot=%" PRIu32, (unsigned)blackbox_count(&s_bb),
                 blackbox_boot(&s_bb));
    } else {
        /* Expected after a power loss or the first flash; a warning so a surprise FRESH stands out. */
        ESP_LOGW(TAG_BLACKBOX, "FRESH (%s)", blackbox_why_name(why));
    }
    /* Verified result: sizeof the RTC struct <= 600. The address shows where the linker put it
     * (0x5000xxxx = RTC slow memory). */
    ESP_LOGI(TAG_BLACKBOX, "size=%u of %u bytes at %p", (unsigned)sizeof(blackbox_store_t), (unsigned)len, buf);

    /* T14: the watchdog ISR hook (hal_wdt.c) left the names of the hung tasks in RTC RAM. Taking it
     * now clears it, so it is reported once. The record keeps them as bits in aux, the log as text. */
    char culprit[HAL_RTCMEM_CULPRIT_MAX + 1];
    const bool has_culprit = hal_rtcmem_culprit_take(culprit, sizeof(culprit));
    const uint16_t aux = has_culprit ? culprit_bits(culprit) : 0U;

    blackbox_add(&s_bb, BB_EV_RESET, (uint8_t)reset->code, aux, tick_ms());
    if (has_culprit) {
        ESP_LOGI(TAG_BLACKBOX, "+ RESET %d (%s) culprit=%s aux=0x%04x", reset->code, reset->name, culprit,
                 (unsigned)aux);
    } else {
        ESP_LOGI(TAG_BLACKBOX, "+ RESET %d (%s)", reset->code, reset->name);
    }
}

/* Return true once `*next_us` has passed, and move it one period on. The new deadline is the
 * old one plus the period (not now_us plus the period), so a repeating job stays on its grid. */
static bool deadline_due(int64_t *next_us, int64_t now_us, uint32_t period_ms)
{
    if (now_us < *next_us) {
        return false;
    }
    const int64_t period_us = (int64_t)period_ms * US_PER_MS;
    *next_us += period_us;
    if (*next_us <= now_us) {
        /* The loop stalled for more than a period: skip the missed runs, don't burst them. */
        *next_us = now_us + period_us;
    }
    return true;
}

/* Probe every ordinary 7-bit address once and log who answered. Nothing here aborts: a missing
 * or unplugged sensor is a normal answer for a scan.
 * Returns ESP_OK if the scan ran to the end, or the bus error that stopped it. */
static esp_err_t i2c_scan(void)
{
    esp_err_t result = ESP_OK;
    int found = 0;

    /* `unsigned int`, not uint8_t: with a uint8_t counter, a last address of 0xFF would make
     * `addr <= last` always true and the loop would never end. */
    for (unsigned int addr = APP_I2C_SCAN_FIRST_ADDR; addr <= APP_I2C_SCAN_LAST_ADDR; addr++) {
        const esp_err_t err = hal_i2c_probe((uint8_t)addr);
        if (err == ESP_OK) {
            ESP_LOGI(TAG_I2C, "found 0x%02x", addr);
            found++;
        } else if (err != ESP_ERR_NOT_FOUND) {
            /* NOT_FOUND is the expected answer at an empty address. Anything else (TIMEOUT) means
             * the bus itself is broken, so every further address would fail the same way, each
             * costing tens of ms: stop the scan here. */
            ESP_LOGW(TAG_I2C, "probe 0x%02x: %s, scan stopped", addr, esp_err_to_name(err));
            result = err;
            break;
        }
    }

    if (result == ESP_OK) {
        ESP_LOGI(TAG_I2C, "%d device(s)", found);
    } else {
        /* A stopped scan only saw part of the range, so its count must not look like a full answer. */
        ESP_LOGW(TAG_I2C, "%d device(s) before the scan stopped", found);
    }
    return result;
}

/* Boot-only I2C check: scan, repair the bus if the scan hit a bus fault, then the error total.
 * The sensor IDs are not read here: mpu6050_init() (T06) and bmp280_init() (T05) check them. */
static void i2c_check(void)
{
    if (i2c_scan() != ESP_OK) {
        /* Once, not in a loop: a bus that one reset does not fix needs a look at the wiring, and
         * the sensor bring-up after this will show the failure in the log. */
        const esp_err_t err = hal_i2c_bus_reset();
        ESP_LOGW(TAG_I2C, "bus reset: %s", esp_err_to_name(err));
    }

    /* Running total since boot (hal_i2c_error_count()). */
    ESP_LOGI(TAG_I2C, "errors=%" PRIu32, hal_i2c_error_count());
}

/* T06, boot only: identify, reset and wake the accelerometer, set it up for 1 kHz at +-2 g, and log
 * the setup registers as read back from the chip.
 * Nothing here stops the firmware (no ESP_ERROR_CHECK), same rule as bmp280_bringup().
 * Returns true only if every step worked, so the chip is measuring and reading it makes sense. */
static bool mpu6050_bringup(void)
{
    uint8_t who_am_i = 0U;
    esp_err_t err = mpu6050_init(s_dev_mpu6050, &who_am_i);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG_MPU6050, "who_am_i=0x%02x is not an MPU-6050, no vibration", who_am_i);
        return false;
    }
    if (err != ESP_OK && err != MPU6050_ERR_READBACK) {
        ESP_LOGW(TAG_MPU6050, "init: %s, no vibration", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG_MPU6050, "who_am_i=0x%02x", who_am_i);

    if (err == ESP_OK) {
        /* T06 step 2: DLPF_CFG = 1 (gyro output rate 1 kHz), SMPLRT_DIV = 0 (1 kHz / (1 + 0)), +-2 g. */
        err = mpu6050_configure(s_dev_mpu6050, MPU6050_DLPF_184HZ, 0U, MPU6050_ACCEL_2G);
    }
    if (err == ESP_OK) {
        /* T07 step 1: INT high once per sample, latched until the next read. */
        err = mpu6050_int_config(s_dev_mpu6050);
    }

    /* Read all four back for one log line, also after a READBACK failure: then the line shows
     * what the chip really holds, which says which write did not stick. */
    mpu6050_setup_t setup = {0};
    const esp_err_t read_err = mpu6050_read_setup(s_dev_mpu6050, &setup);
    if (read_err != ESP_OK) {
        ESP_LOGW(TAG_MPU6050, "setup read: %s, no vibration", esp_err_to_name(read_err));
        return false;
    }
    ESP_LOGI(TAG_MPU6050,
             "pwr_mgmt_1=0x%02x pwr_mgmt_2=0x%02x config=0x%02x smplrt_div=0x%02x accel_config=0x%02x "
             "int_pin_cfg=0x%02x int_enable=0x%02x",
             setup.pwr_mgmt_1, setup.pwr_mgmt_2, setup.config, setup.smplrt_div, setup.accel_config, setup.int_pin_cfg,
             setup.int_enable);
    if (err != ESP_OK) {
        ESP_LOGW(TAG_MPU6050, "setup: %s, no vibration", esp_err_to_name(err));
        return false;
    }
    return true;
}

/* T05, boot only: identify and reset the temperature sensor, read and log its calibration, then
 * configure it and log the configuration read back from the chip.
 * Nothing here stops the firmware (no ESP_ERROR_CHECK): without this sensor there is no
 * temperature, but vibration, buttons and LEDs must still work.
 * Returns true only if every step worked; then s_bmp280_calib holds the calibration and the chip
 * is measuring, so reading it makes sense. */
static bool bmp280_bringup(void)
{
    uint8_t chip_id = 0U;
    esp_err_t err = bmp280_init(s_dev_bmp280, &chip_id);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        /* The ID was read but is not 0x58/0x60: print it, it tells what is really at that address. */
        ESP_LOGW(TAG_BMP280, "id=0x%02x is not a BMP280/BME280, no temperature", chip_id);
        return false;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG_BMP280, "init: %s, no temperature", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG_BMP280, "id=0x%02x", chip_id);

    bmp280_calib_t calib = {0};
    err = bmp280_read_calib(s_dev_bmp280, &calib);
    if (err != ESP_OK) {
        ESP_LOGW(TAG_BMP280, "calib: %s, no temperature", esp_err_to_name(err));
        return false;
    }
    /* PRIu16 / PRId16 match the fields' declared types, so the format and the value can never
     * disagree about the sign (dig_T1/dig_P1 are unsigned, the rest signed). */
    ESP_LOGI(TAG_BMP280, "dig_T1=%" PRIu16 " dig_T2=%" PRId16 " dig_T3=%" PRId16, calib.dig_T1, calib.dig_T2,
             calib.dig_T3);
    ESP_LOGI(TAG_BMP280,
             "dig_P1=%" PRIu16 " dig_P2=%" PRId16 " dig_P3=%" PRId16 " dig_P4=%" PRId16 " dig_P5=%" PRId16
             " dig_P6=%" PRId16 " dig_P7=%" PRId16 " dig_P8=%" PRId16 " dig_P9=%" PRId16,
             calib.dig_P1, calib.dig_P2, calib.dig_P3, calib.dig_P4, calib.dig_P5, calib.dig_P6, calib.dig_P7,
             calib.dig_P8, calib.dig_P9);

    /* The settings T05 step 3 asks for: the least oversampling (x1 for both measurements), the
     * shortest rest between measurements, no filter, and normal mode so the chip keeps measuring
     * on its own. */
    uint8_t ctrl_meas = 0U;
    uint8_t config = 0U;
    err = bmp280_configure(s_dev_bmp280, BMP280_OSRS_X1, BMP280_OSRS_X1, BMP280_TSB_0_5_MS, BMP280_FILTER_OFF,
                           BMP280_MODE_NORMAL, &ctrl_meas, &config);
    if (err == BMP280_ERR_READBACK) {
        /* The chip answered, but holds something else than was written: print what it holds. */
        ESP_LOGW(TAG_BMP280, "read back ctrl_meas=0x%02x config=0x%02x, not what was written, no temperature",
                 ctrl_meas, config);
        return false;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG_BMP280, "configure: %s, no temperature", esp_err_to_name(err));
        return false;
    }
    /* Both values come from the read-back, not from what was sent: this line proves the chip
     * stored them. */
    ESP_LOGI(TAG_BMP280, "ctrl_meas=0x%02x config=0x%02x", ctrl_meas, config);

    /* Stored only now, so the calibration of a half-brought-up sensor is never used. */
    s_bmp280_calib = calib;
    return true;
}

/* T07: everything that touches the I2C bus at boot, run by the sampler task on CORE 1 before its
 * loop (sampler_task_start(sensors_boot)). Why there and not in app_main: i2c_new_master_bus()
 * allocates the I2C interrupt on the core that calls it. Created from app_main it sat on core 0,
 * where every log line delayed it: read_max 450-630 us, the slowest read always 5 ms into the
 * second, right when app_main printed the stats. On core 1 the I2C interrupt, the data-ready ISR
 * and the sampler share a core that logs nothing in steady state.
 * Fills *out and returns true if the MPU-6050 is measuring; a failed BMP280 is left out
 * (out->bmp = HAL_I2C_DEV_INVALID) and vibration runs without it. */
static bool sensors_boot(sampler_config_t *out)
{
    /* A bus that cannot be created means a wrong pin or setting: stop at boot like the LEDs.
     * The scan and ID reads below must never stop the firmware, so they have no ESP_ERROR_CHECK. */
    const uint32_t i2c_scl_hz = APP_I2C_SCL_HZ;
    ESP_ERROR_CHECK(hal_i2c_init(PIN_I2C_SDA, PIN_I2C_SCL, i2c_scl_hz));
    ESP_LOGI(TAG_I2C, "%" PRIu32 " Hz sda=%d scl=%d", i2c_scl_hz, PIN_I2C_SDA, PIN_I2C_SCL);
    /* Registering sends nothing on the bus, so it cannot fail because a sensor is unplugged;
     * a failure here is a configuration error (duplicate address, table too small): stop. */
    ESP_ERROR_CHECK(hal_i2c_add_device((uint8_t)APP_I2C_ADDR_MPU6050, &s_dev_mpu6050));
    ESP_ERROR_CHECK(hal_i2c_add_device((uint8_t)APP_I2C_ADDR_BMP280, &s_dev_bmp280));
    i2c_check();

    /* Only a sensor that is awake and set up is worth sampling. */
    const bool mpu6050_ok = mpu6050_bringup();
    const bool bmp280_ok = bmp280_bringup();
    out->mpu = s_dev_mpu6050;
    out->bmp = bmp280_ok ? s_dev_bmp280 : HAL_I2C_DEV_INVALID;
    out->calib = s_bmp280_calib;
    return mpu6050_ok;
}

void app_main(void)
{
    const hal_reset_reason_t reset = hal_sys_reset_reason();

    /* One fact per line, so each Verified-result line can be matched on its own. */
    ESP_LOGI(TAG_BOOT, "idf=%s", hal_sys_idf_version());
    ESP_LOGI(TAG_BOOT, "reset_reason=%d (%s)", reset.code, reset.name);
    ESP_LOGI(TAG_BOOT, "free_heap=%" PRIu32, hal_sys_free_heap());
    ESP_LOGI(TAG_BOOT, "min_free_heap=%" PRIu32, hal_sys_min_free_heap());

    /* First, before any task runs: the RESET record must be the first entry of this boot (§6). */
    blackbox_start(&reset);

    /* T16 step 2: after a deep-sleep wake, the WAKE record follows the RESET record: which button woke
     * us (EXT1 pin mask; GPIO4/5 fit in the 8-bit arg) and the sleep-cycle count from the header. */
    if (reset.code == HAL_RESET_DEEPSLEEP) {
        hal_wake_info_t wake;
        hal_sleep_wake_info(&wake);
        const uint32_t cycles = blackbox_sleep_cycles(&s_bb);
        blackbox_add(&s_bb, BB_EV_WAKE, (uint8_t)(wake.ext1_pins & 0xFFU), (uint16_t)cycles, tick_ms());
        ESP_LOGI(TAG_BOOT, "reset_reason=%d (%s) wake=%s pins=0x%02" PRIx64 " cycles=%" PRIu32, reset.code, reset.name,
                 ((wake.causes & HAL_WAKE_EXT1) != 0U) ? "EXT1" : "OTHER", wake.ext1_pins, cycles);
    }

    /* All four LEDs start as LOW outputs. Blue too: LEDC only takes over the pin's output
     * signal, so the GPIO setup still decides the pulls (both off) and the level before PWM. */
    /* Init errors mean a wrong pin or setting in board_pins.h / app_config.h: stop at boot. */
    ESP_ERROR_CHECK(hal_gpio_led_init(PIN_LED_GREEN));
    ESP_ERROR_CHECK(hal_gpio_led_init(PIN_LED_YELLOW));
    ESP_ERROR_CHECK(hal_gpio_led_init(PIN_LED_RED));
    ESP_ERROR_CHECK(hal_gpio_led_init(PIN_LED_BLUE));
    /* This logs "W ledc: GPIO 14 is not usable, maybe conflict with others". Harmless and expected:
     * gpio_config() above reserved the pin as an output (esp_driver_gpio gpio.c:390 in v6.1.1) and
     * ledc_channel_config() warns when it finds that reservation (ledc.c:826-828), then takes the
     * pin's output signal anyway. */
    ESP_ERROR_CHECK(hal_ledc_init(PIN_LED_BLUE, APP_LEDC_FREQ_HZ, (uint8_t)APP_LEDC_RES_BITS));

    /* Before the sampler: its first window goes into the control task's queue. */
    /* Hands over the black box: after this line app_main never writes it again (one writer). */
    if (!control_task_start(&s_bb)) {
        ESP_LOGE(TAG_BOOT, "control task not created");
    }
    /* T10: the 1 kHz button tick. Started from app_main, so its interrupt sits on core 0 with the
     * control task, away from the sampler's data-ready ISR on core 1. */
    if (!buttons_start()) {
        ESP_LOGE(TAG_BOOT, "buttons not started");
    }

    /* The I2C bus and both sensors are brought up by sensors_boot(), which the sampler task runs
     * on core 1 before its loop: see there. */
    const bool sampler_ok = sampler_task_start(sensors_boot);
    if (!sampler_ok) {
        /* Out of memory at boot: no sensors, but LEDs and the status line run on. */
        ESP_LOGE(TAG_BOOT, "sampler task not created, no sensors");
    }

    /* Every deadline below is an absolute time on the µs clock, so nothing drifts even though
     * each loop pass takes a little longer than APP_MAIN_LOOP_MS. */
    const int64_t start_us = hal_time_now_us();
    int64_t next_status_us = start_us + ((int64_t)APP_STATUS_LOG_PERIOD_MS * US_PER_MS);

    while (1) {
        const int64_t now_us = hal_time_now_us();

        if (deadline_due(&next_status_us, now_us, APP_STATUS_LOG_PERIOD_MS)) {
            const int64_t uptime_s = now_us / US_PER_S;
            /* free_heap that keeps falling means a leak (§9); min_free_heap is the lowest it ever was. */
            ESP_LOGI(TAG_STATUS, "uptime_s=%" PRId64 " free_heap=%" PRIu32 " min_free_heap=%" PRIu32, uptime_s,
                     hal_sys_free_heap(), hal_sys_min_free_heap());
        }

        /* The loop's wait: up to APP_MAIN_LOOP_MS for the sampler's report, which is logged HERE
         * (core 0, priority 1), not in the sampler. Without a sampler task it would return at once,
         * so wait the usual way then. pdMS_TO_TICKS is exact because CONFIG_FREERTOS_HZ=1000. */
        if (!sampler_ok) {
            vTaskDelay(pdMS_TO_TICKS(APP_MAIN_LOOP_MS));
        } else {
            (void)sampler_report_log(APP_MAIN_LOOP_MS);
        }
    }
}
