#pragma once

/* Application constants. Spec section numbers refer to TASK.md. */

/* §1: accelerometer sample rate in active mode. */
#define APP_SAMPLE_RATE_HZ 1000U

/* §2 / constraint 4: length of one analysis window. */
#define APP_WINDOW_MS 50U

/* Samples in one window: 1000 * 50 / 1000 = 50. */
#define APP_SAMPLES_PER_WINDOW ((APP_SAMPLE_RATE_HZ * APP_WINDOW_MS) / 1000U)

/* Integer division would silently drop a remainder (like pdMS_TO_TICKS(5) at 100 Hz),
 * so refuse to compile if the window is not a whole number of samples. */
_Static_assert((APP_SAMPLE_RATE_HZ * APP_WINDOW_MS) % 1000U == 0U, "window must hold a whole number of samples");

/* §8: standby sample rate. */
#define APP_STANDBY_RATE_HZ 10U

/* T02: boot-log repeat period. */
#define APP_STATUS_LOG_PERIOD_MS 10000U

/* §5 / T03: blue load LED PWM. 5 kHz is far above what the eye (or the camera) sees as flicker. */
#define APP_LEDC_FREQ_HZ 5000U
/* 8 bits: duty 0..256, where 256 = always on. */
#define APP_LEDC_RES_BITS 8U

/* §1 / T04: one I2C bus for both sensors at 400 kHz (fast mode). */
#define APP_I2C_SCL_HZ 400000U

/* T04: 7-bit addresses of the two sensors, registered with the HAL at boot.
 * MPU-6050 (GY-521): 0x68 with its AD0 pin low.
 * BMP280: 0x76 with SDO low, confirmed on the bench 2026-11-09 (0x77 if SDO were high). */
#define APP_I2C_ADDR_MPU6050 0x68U
#define APP_I2C_ADDR_BMP280 0x76U

/* T04: address range of the bus scan. 0x00..0x07 and 0x78..0x7F are reserved by the I2C
 * specification for special purposes, so no ordinary device sits there. */
#define APP_I2C_SCAN_FIRST_ADDR 0x08U
#define APP_I2C_SCAN_LAST_ADDR 0x77U
_Static_assert(APP_I2C_SCAN_FIRST_ADDR <= APP_I2C_SCAN_LAST_ADDR && APP_I2C_SCAN_LAST_ADDR <= 0x7FU,
               "scan range must be a valid 7-bit address range");

/* T05 temporary temperature task (temp_rate_task in main.c); the T07 sampler task replaces it.
 * Period: one raw temperature read every 6 ms. With CONFIG_FREERTOS_HZ=1000 that is exactly 6 ticks.
 * Stack in BYTES: ESP-IDF's xTaskCreate takes bytes, not words like vanilla FreeRTOS
 * (freertos/task.h, usStackDepth). ESP_LOGI's printf-style formatting is the deepest call here,
 * and 3 KB leaves room for it.
 * Priority 2: one above app_main (ESP_TASK_MAIN_PRIO = 1, esp_task.h), so app_main's status log
 * can never make a read late. */
#define APP_TEMP_TASK_PERIOD_MS 6U
#define APP_TEMP_TASK_STACK_BYTES 3072U
#define APP_TEMP_TASK_PRIO 2U

/* T06 step 3, TEMPORARY: the accelerometer is polled at 10 Hz from the app_main loop (polling is
 * allowed only in this bring-up task; T07 replaces it with the data-ready interrupt at 1 kHz).
 * The chip still makes 1000 samples per second; this only picks one in every 100 for the log. */
#define APP_MPU_POLL_PERIOD_MS 100U

/* T06: zero-g offsets of THIS GY-521's accelerometer, in raw counts at +-2 g, subtracted before
 * the magnitude. Measured 2026-11-28 with a two-point test per axis (board flat / chip down, and
 * the four edges): offset = (reading with the axis up + reading with the axis down) / 2.
 *   x: (16956 + -15750) / 2 = +603   (+0.037 g)
 *   y: (16278 + -16437) / 2 =  -80   (-0.005 g, rounded from -79.5)
 *   z: (19200 + -14118) / 2 = +2541  (+0.155 g; datasheet typical is +-80 mg, so this chip is off)
 * Sensitivity from the same readings, (up - down) / 2: 16353 / 16358 / 16659 counts/g, all within
 * 2 % of 16384, so only the offsets are corrected. A different module needs its own numbers. */
#define APP_MPU_OFFSET_X 603
#define APP_MPU_OFFSET_Y (-80)
#define APP_MPU_OFFSET_Z 2541

/* Period of the app_main loop. Timing inside the loop comes from the µs clock, not from
 * counting loops, so this only sets how quickly a change is noticed (at most this late). */
#define APP_MAIN_LOOP_MS 10U
