#pragma once

/*
 * mpu6050: register-level driver for the InvenSense MPU-6050 on the GY-521 module (T06, ADR-006).
 * Identify, reset and wake the chip (mpu6050_init), set its sample rate, filter and range
 * (mpu6050_configure), read the four setup registers back for the log (mpu6050_read_setup) and
 * read one accelerometer sample (mpu6050_read_accel).
 * The chip is reached only through hal_i2c. The driver never logs: it returns an esp_err_t and
 * main/ decides what to print or count. Register names and numbers: "MPU-6000 and MPU-6050
 * Register Map and Descriptions", rev 4.2.
 */

#include <stdint.h>

#include "esp_err.h"
#include "hal_i2c.h"

/* Returned when the chip answered but holds other values than were written. Same code and same
 * reason as BMP280_ERR_READBACK: hal_i2c never returns it, so it cannot be mistaken for a NACK
 * (ESP_ERR_INVALID_RESPONSE) or a stuck bus (ESP_ERR_TIMEOUT). */
#define MPU6050_ERR_READBACK ESP_ERR_NOT_FINISHED

/* DLPF_CFG codes for CONFIG (register 26) bits 2:0. Named after the accelerometer bandwidth.
 * Only the one this project uses is defined; the register map's table lists the rest. */
#define MPU6050_DLPF_184HZ 0x01U

/* AFS_SEL codes for ACCEL_CONFIG (register 28) bits 4:3: the accelerometer full-scale range. */
#define MPU6050_ACCEL_2G 0x00U
#define MPU6050_ACCEL_4G 0x01U
#define MPU6050_ACCEL_8G 0x02U
#define MPU6050_ACCEL_16G 0x03U

/* Counts per g at +-2 g (MPU6050_ACCEL_2G): the int16 range spread over 4 g. Register map,
 * ACCEL_CONFIG / ACCEL_XOUT: AFS_SEL = 0 -> 16384 LSB/g. */
#define MPU6050_COUNTS_PER_G_2G 16384

/* LP_WAKE_CTRL codes (PWR_MGMT_2 bits 7:6): how often the chip wakes itself in cycle mode (T15).
 * These four are all the chip offers: there is no 10 Hz. */
#define MPU6050_LP_WAKE_1_25HZ 0x00U
#define MPU6050_LP_WAKE_5HZ 0x01U
#define MPU6050_LP_WAKE_20HZ 0x02U
#define MPU6050_LP_WAKE_40HZ 0x03U

/* The four setup registers as the chip holds them, for the log and for checks. */
typedef struct {
    uint8_t pwr_mgmt_1;   /* register 107 (0x6B) */
    uint8_t pwr_mgmt_2;   /* register 108 (0x6C), T15 */
    uint8_t config;       /* register 26 (0x1A) */
    uint8_t smplrt_div;   /* register 25 (0x19) */
    uint8_t accel_config; /* register 28 (0x1C) */
    uint8_t int_pin_cfg;  /* register 55 (0x37), T07 */
    uint8_t int_enable;   /* register 56 (0x38), T07 */
} mpu6050_setup_t;

/** Check that `dev` is an MPU-6050 (WHO_AM_I = 0x68), reset it, wait 100 ms, then wake it with
 *  the X-gyro PLL as its clock (PWR_MGMT_1 = 0x01) and read that back.
 *  `*out_who_am_i` gets the ID whenever the ID read worked, also when the ID is wrong, so the
 *  caller can log what answered.
 *  Returns ESP_OK; ESP_ERR_INVALID_ARG for a NULL `out_who_am_i`; ESP_ERR_NOT_SUPPORTED for any
 *  other ID (nothing is written to that chip); MPU6050_ERR_READBACK if PWR_MGMT_1 does not read
 *  back 0x01; otherwise the hal_i2c error.
 *  Blocks for about 100 ms while other tasks run. Boot only, from a task, never from an ISR. */
esp_err_t mpu6050_init(hal_i2c_dev_t dev, uint8_t *out_who_am_i);

/** Set the digital low-pass filter (`dlpf_cfg`: MPU6050_DLPF_*), the sample-rate divider
 *  (`smplrt_div`: sample rate = gyro output rate / (1 + smplrt_div)) and the accelerometer range
 *  (`accel_fs`: MPU6050_ACCEL_*), then read all three back.
 *  Call after mpu6050_init(). Self-test and the FSYNC input stay off.
 *  Returns ESP_OK; ESP_ERR_INVALID_ARG for a code that is not one of the defines above (nothing
 *  is written then); MPU6050_ERR_READBACK if a register reads back different; otherwise the
 *  hal_i2c error. Task context only, never from an ISR. */
esp_err_t mpu6050_configure(hal_i2c_dev_t dev, uint8_t dlpf_cfg, uint8_t smplrt_div, uint8_t accel_fs);

/** Make the INT pin signal "new sample ready" (T07, ADR-001): INT_PIN_CFG = 0x30 (active high,
 *  push-pull, latched, cleared by ANY register read), then INT_ENABLE = 0x01 (DATA_RDY_EN only).
 *  Both are read back. After this the pin goes high once per sample (1 kHz with the T06 setup)
 *  and stays high until the next register read, normally the mpu6050_read_accel() of the sampler.
 *  Call after mpu6050_configure(). Returns ESP_OK; MPU6050_ERR_READBACK if a register reads back
 *  different; otherwise the hal_i2c error. Task context only, never from an ISR. */
esp_err_t mpu6050_int_config(hal_i2c_dev_t dev);

/** Standby (T15, ADR-004): switch the chip to accelerometer-only cycle mode. Writes, each read back:
 *  INT_ENABLE = 0x00 (no data-ready), PWR_MGMT_1 = 0x08 (internal clock, temperature off),
 *  PWR_MGMT_2 = lp_wake << 6 | 0x07 (wake rate, gyros in standby), PWR_MGMT_1 = 0x28 (CYCLE).
 *  With MPU6050_LP_WAKE_20HZ the result is pwr_mgmt_1 = 0x28, pwr_mgmt_2 = 0x87. Afterwards the
 *  accelerometer registers hold the latest self-timed sample; read them with mpu6050_read_accel().
 *  `lp_wake`: MPU6050_LP_WAKE_*. Returns ESP_OK; ESP_ERR_INVALID_ARG for another code (nothing is
 *  written); MPU6050_ERR_READBACK if a register reads back different; otherwise the hal_i2c error
 *  (the chip may then be half-way: call mpu6050_set_active() to get back to a known state).
 *  The sampler must be parked first: INT stops here. Task context only, never from an ISR. */
esp_err_t mpu6050_set_cycle_mode(hal_i2c_dev_t dev, uint8_t lp_wake);

/** Back to active 1 kHz sampling after mpu6050_set_cycle_mode(): PWR_MGMT_2 = 0x00, PWR_MGMT_1 =
 *  0x01 (X-gyro PLL), INT_ENABLE = 0x01 (data-ready), each read back. CONFIG, SMPLRT_DIV and
 *  INT_PIN_CFG are unchanged from mpu6050_configure() / mpu6050_int_config().
 *  Returns ESP_OK; MPU6050_ERR_READBACK if a register reads back different; otherwise the hal_i2c
 *  error. The sampler must be ready for data-ready before this call. Task context only. */
esp_err_t mpu6050_set_active(hal_i2c_dev_t dev);

/** T17: after the PLL is selected the chip changes its clock source over a few ms, and the sample
 *  intervals made meanwhile are stretched (bench 2026-12-04, 5/5 resumes: one dt of 1050-1051 us at
 *  2-6 ms, one of 1012-1013 us at 17-20 ms, then clean). Wait this long between the two halves below. */
#define MPU6050_CLOCK_SETTLE_MS 30U

/** First half of mpu6050_set_active(): PWR_MGMT_2 = 0x00, PWR_MGMT_1 = 0x01 (X-gyro PLL), read back.
 *  Data-ready stays off, so INT stays quiet while the clock settles. Task context only. */
esp_err_t mpu6050_set_active_clock(hal_i2c_dev_t dev);

/** Second half: INT_ENABLE = 0x01 (data-ready), read back. From here INT pulses at the sample rate;
 *  the sampler must be ready for data-ready before this call. Task context only. */
esp_err_t mpu6050_data_ready_enable(hal_i2c_dev_t dev);

/** Deep sleep (T16, ADR-004): INT_ENABLE = 0x00, then PWR_MGMT_1 = 0x40 (SLEEP, internal clock), both
 *  read back. Returns ESP_OK; MPU6050_ERR_READBACK; otherwise the hal_i2c error. Task context only. */
esp_err_t mpu6050_sleep(hal_i2c_dev_t dev);

/** Register dump helper: read PWR_MGMT_1, PWR_MGMT_2, CONFIG, SMPLRT_DIV, ACCEL_CONFIG, INT_PIN_CFG and
 *  INT_ENABLE into `*out`.
 *  Returns ESP_OK; ESP_ERR_INVALID_ARG for a NULL `out`; otherwise the hal_i2c error.
 *  Task context only, never from an ISR. */
esp_err_t mpu6050_read_setup(hal_i2c_dev_t dev, mpu6050_setup_t *out);

/** Read one accelerometer sample (registers 59..64, 0x3B..0x40) in one 6-byte transfer.
 *  Raw counts: at ±2 g, 1 g is 16384 counts.
 *  Returns ESP_OK; ESP_ERR_INVALID_ARG if any output is NULL; otherwise the hal_i2c error, and the
 *  outputs are left unchanged. Task context only, never from an ISR. */
esp_err_t mpu6050_read_accel(hal_i2c_dev_t dev, int16_t *out_x, int16_t *out_y, int16_t *out_z);
