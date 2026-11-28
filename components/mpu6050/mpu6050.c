#include "mpu6050.h"

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "hal_i2c.h"
#include "hal_time.h"

/* Register addresses (Register Map rev 4.2; decimal number in the comment, as the map lists them). */
#define MPU6050_REG_SMPLRT_DIV 0x19U   /* 25 */
#define MPU6050_REG_CONFIG 0x1AU       /* 26: EXT_SYNC_SET[5:3], DLPF_CFG[2:0] */
#define MPU6050_REG_ACCEL_CONFIG 0x1CU /* 28: XA_ST, YA_ST, ZA_ST [7:5], AFS_SEL[4:3] */
#define MPU6050_REG_INT_PIN_CFG 0x37U  /* 55: how the INT pin behaves */
#define MPU6050_REG_INT_ENABLE 0x38U   /* 56: which events drive the INT pin */
#define MPU6050_REG_ACCEL_XOUT_H 0x3BU /* 59: first of 6 bytes X_H X_L Y_H Y_L Z_H Z_L */
#define MPU6050_REG_PWR_MGMT_1 0x6BU   /* 107 */
#define MPU6050_REG_WHO_AM_I 0x75U     /* 117; moved here from main/app_config.h (T04 bring-up) */

/* WHO_AM_I holds bits 6:1 of the I2C address, without AD0, so it reads 0x68 at either address. */
#define MPU6050_WHO_AM_I_VALUE 0x68U

/* PWR_MGMT_1 bits. */
#define MPU6050_PWR_DEVICE_RESET 0x80U     /* bit 7: all registers to their defaults; clears itself */
#define MPU6050_PWR_CLKSEL_PLL_XGYRO 0x01U /* CLKSEL[2:0] = 1, SLEEP (bit 6) = 0, CYCLE = 0, TEMP_DIS = 0 */

/* T06 step 1: wait 100 ms after DEVICE_RESET before talking to the chip again. hal_time_delay_ms()
 * adds up to one tick, so this is 100-101 ms. */
#define MPU6050_RESET_WAIT_MS 100U

/* Field layout. */
#define MPU6050_DLPF_MASK 0x07U      /* CONFIG bits 2:0 */
#define MPU6050_CONFIG_DEFINED 0x3FU /* CONFIG bits 7:6 are reserved, so the read-back skips them */
#define MPU6050_AFS_SEL_SHIFT 3U     /* ACCEL_CONFIG bits 4:3 */
#define MPU6050_AFS_SEL_MASK 0x03U
#define MPU6050_ACCEL_DEFINED 0xF8U /* ACCEL_CONFIG bits 2:0 are reserved in rev 4.2 */

/* INT_PIN_CFG bits (register 55). A bit left 0 picks the other option, named in the comment. */
#define MPU6050_INT_LEVEL_LOW 0x80U    /* bit 7: 1 = active low;   0 = active high (we use 0) */
#define MPU6050_INT_OPEN_DRAIN 0x40U   /* bit 6: 1 = open drain;   0 = push-pull (we use 0) */
#define MPU6050_INT_LATCH_EN 0x20U     /* bit 5: 1 = stay high until cleared; 0 = a 50 us pulse */
#define MPU6050_INT_RD_CLEAR_ANY 0x10U /* bit 4: 1 = ANY register read clears it; 0 = only INT_STATUS */
#define MPU6050_INT_PIN_CFG_DEFINED 0xFEU /* bit 0 is reserved in rev 4.2 */

/* INT_ENABLE bits (register 56). Only DATA_RDY_EN is set; FIFO_OFLOW_EN (bit 4) and
 * I2C_MST_INT_EN (bit 3) stay 0, the other bits are reserved. */
#define MPU6050_INT_DATA_RDY_EN 0x01U
#define MPU6050_INT_ENABLE_DEFINED 0x19U

#define MPU6050_ACCEL_LEN 6U

/* Compare mask for registers with no reserved bits: every bit must read back as written. */
#define MPU6050_ALL_BITS 0xFFU

/* Highest DLPF_CFG code; 7 is "reserved" in the register map. */
#define MPU6050_DLPF_MAX 0x06U

/* Two bytes, MOST significant first (the MPU-6050 order; the BMP280 calibration was the other way
 * round), as a signed 16-bit number. The bytes are combined in unsigned arithmetic first (at most
 * 0xFFFF, no sign bit involved), then the cast reinterprets them as two's complement: 0xC000 is
 * 49152 as uint16_t but -16384 as int16_t. That conversion is implementation-defined in C11
 * (6.3.1.3); GCC and Clang wrap modulo 2^16, which is exactly the two's-complement value. */
static int16_t s16_be(const uint8_t *bytes)
{
    return (int16_t)(uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
}

/* Write one register and read it back. `defined` masks out reserved bits, which the chip may hold
 * at any value. A write the chip ACKed is not proof it was stored; only the read-back is. */
static esp_err_t write_checked(hal_i2c_dev_t dev, uint8_t reg, uint8_t value, uint8_t defined)
{
    esp_err_t err = hal_i2c_write_reg(dev, reg, value);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t readback = 0U;
    err = hal_i2c_read_regs(dev, reg, &readback, sizeof(readback));
    if (err != ESP_OK) {
        return err;
    }
    return ((readback & defined) == (value & defined)) ? ESP_OK : MPU6050_ERR_READBACK;
}

esp_err_t mpu6050_init(hal_i2c_dev_t dev, uint8_t *out_who_am_i)
{
    if (out_who_am_i == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Identify before writing anything: the reset must never reach an unknown chip at this address. */
    uint8_t id = 0U;
    esp_err_t err = hal_i2c_read_regs(dev, (uint8_t)MPU6050_REG_WHO_AM_I, &id, sizeof(id));
    if (err != ESP_OK) {
        return err;
    }
    *out_who_am_i = id;
    if (id != MPU6050_WHO_AM_I_VALUE) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    /* The ESP32 can restart (crash, watchdog, flashing) while the GY-521 stays powered and keeps
     * the settings of the last run. A reset puts it back into one known state. Exactly 0x80: the
     * reset overwrites the other bits anyway, so they are written as 0 to say nothing. */
    err = hal_i2c_write_reg(dev, (uint8_t)MPU6050_REG_PWR_MGMT_1, (uint8_t)MPU6050_PWR_DEVICE_RESET);
    if (err != ESP_OK) {
        return err;
    }

    /* Nothing is read during the wait: the chip is restarting, and a NACKed read would be counted
     * as an I2C error (§1). After it, PWR_MGMT_1 is 0x40: asleep, internal 8 MHz clock. */
    hal_time_delay_ms(MPU6050_RESET_WAIT_MS);

    /* One write clears SLEEP and selects the PLL. 0x01 compares all 8 bits: DEVICE_RESET must
     * have cleared itself, and SLEEP must really be 0. A read-back of 0x40 means the wake write
     * was lost. */
    return write_checked(dev, (uint8_t)MPU6050_REG_PWR_MGMT_1, (uint8_t)MPU6050_PWR_CLKSEL_PLL_XGYRO,
                         (uint8_t)MPU6050_ALL_BITS);
}

esp_err_t mpu6050_configure(hal_i2c_dev_t dev, uint8_t dlpf_cfg, uint8_t smplrt_div, uint8_t accel_fs)
{
    /* Check every argument before the first write, so a bad argument never changes the chip.
     * DLPF_CFG 7 is reserved, so it is refused. Every smplrt_div value
     * 0..255 is valid, so it needs no check. */
    if (dlpf_cfg > MPU6050_DLPF_MAX || accel_fs > MPU6050_ACCEL_16G) {
        return ESP_ERR_INVALID_ARG;
    }

    /* CONFIG: EXT_SYNC_SET = 0 (no FSYNC pin on the GY-521 wiring), DLPF_CFG in bits 2:0.
     * ACCEL_CONFIG: self-test bits 0, AFS_SEL shifted into bits 4:3. The mask before the shift
     * keeps a field from spilling into its neighbour, even if the check above is widened later. */
    const uint8_t config = (uint8_t)(dlpf_cfg & MPU6050_DLPF_MASK);
    const uint8_t accel_config = (uint8_t)((accel_fs & MPU6050_AFS_SEL_MASK) << MPU6050_AFS_SEL_SHIFT);

    /* CONFIG before SMPLRT_DIV: the divider divides the gyro output rate, and DLPF_CFG decides what
     * that rate is. The order does not change the end result, but it reads the way the formula does. */
    esp_err_t err = write_checked(dev, (uint8_t)MPU6050_REG_CONFIG, config, (uint8_t)MPU6050_CONFIG_DEFINED);
    if (err != ESP_OK) {
        return err;
    }
    err = write_checked(dev, (uint8_t)MPU6050_REG_SMPLRT_DIV, smplrt_div, (uint8_t)MPU6050_ALL_BITS);
    if (err != ESP_OK) {
        return err;
    }
    return write_checked(dev, (uint8_t)MPU6050_REG_ACCEL_CONFIG, accel_config, (uint8_t)MPU6050_ACCEL_DEFINED);
}

esp_err_t mpu6050_int_config(hal_i2c_dev_t dev)
{
    /* 0x30 = 0011 0000: active high, push-pull, latched, cleared by any read.
     * Latched + any-read-clear means the pin is high from "sample ready" until the sampler's
     * 6-byte read starts, so its high time is our reaction time (T07 step 1 meter check), and
     * the read we do anyway is also the acknowledge: no extra INT_STATUS read per sample. */
    const uint8_t pin_cfg = (uint8_t)(MPU6050_INT_LATCH_EN | MPU6050_INT_RD_CLEAR_ANY);

    /* Pin behaviour first, then the event: enabling DATA_RDY first would briefly give the
     * power-on pin mode (50 us pulses) before the latch is set. */
    esp_err_t err =
        write_checked(dev, (uint8_t)MPU6050_REG_INT_PIN_CFG, pin_cfg, (uint8_t)MPU6050_INT_PIN_CFG_DEFINED);
    if (err != ESP_OK) {
        return err;
    }
    return write_checked(dev, (uint8_t)MPU6050_REG_INT_ENABLE, (uint8_t)MPU6050_INT_DATA_RDY_EN,
                         (uint8_t)MPU6050_INT_ENABLE_DEFINED);
}

esp_err_t mpu6050_read_setup(hal_i2c_dev_t dev, mpu6050_setup_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* SMPLRT_DIV (0x19), CONFIG (0x1A), GYRO_CONFIG (0x1B) and ACCEL_CONFIG (0x1C) sit next to each
     * other, so one 4-byte burst gets three of them (GYRO_CONFIG is read but not used). */
    uint8_t block[4] = {0};
    esp_err_t err = hal_i2c_read_regs(dev, (uint8_t)MPU6050_REG_SMPLRT_DIV, block, sizeof(block));
    if (err != ESP_OK) {
        return err;
    }
    uint8_t pwr = 0U;
    err = hal_i2c_read_regs(dev, (uint8_t)MPU6050_REG_PWR_MGMT_1, &pwr, sizeof(pwr));
    if (err != ESP_OK) {
        return err;
    }

    /* INT_PIN_CFG (0x37) and INT_ENABLE (0x38) are neighbours: one 2-byte burst. */
    uint8_t ints[2] = {0};
    err = hal_i2c_read_regs(dev, (uint8_t)MPU6050_REG_INT_PIN_CFG, ints, sizeof(ints));
    if (err != ESP_OK) {
        return err;
    }

    out->smplrt_div = block[0];
    out->config = block[1];
    out->accel_config = block[3];
    out->pwr_mgmt_1 = pwr;
    out->int_pin_cfg = ints[0];
    out->int_enable = ints[1];
    return ESP_OK;
}

esp_err_t mpu6050_read_accel(hal_i2c_dev_t dev, int16_t *out_x, int16_t *out_y, int16_t *out_z)
{
    if (out_x == NULL || out_y == NULL || out_z == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* One 6-byte burst, never three 2-byte reads: during a burst the chip serves all six bytes from
     * the same sample, while separate reads could mix x from one sample with z from the next
     * (the same reason as the 3-byte BMP280 temperature read). */
    uint8_t raw[MPU6050_ACCEL_LEN] = {0};
    const esp_err_t err = hal_i2c_read_regs(dev, (uint8_t)MPU6050_REG_ACCEL_XOUT_H, raw, sizeof(raw));
    if (err != ESP_OK) {
        return err;
    }

    *out_x = s16_be(&raw[0]); /* 0x3B ACCEL_XOUT_H, 0x3C _L */
    *out_y = s16_be(&raw[2]); /* 0x3D, 0x3E */
    *out_z = s16_be(&raw[4]); /* 0x3F, 0x40 */
    return ESP_OK;
}
