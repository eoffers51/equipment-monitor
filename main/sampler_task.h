#pragma once

/*
 * sampler_task: the 1 kHz accelerometer path (T07, ADR-001). The MPU-6050 data-ready edge wakes
 * this task through a task notification; the task reads the sample, reads the BMP280 every 6th
 * sample, and keeps the loss and timing counters for §1 and §9. From T07 on it is the only user
 * of the I2C bus after boot.
 */

#include <stdbool.h>
#include <stdint.h>

#include "analysis.h"
#include "bmp280.h"
#include "hal_i2c.h"

/* What the sampler needs from the bring-up. */
typedef struct {
    hal_i2c_dev_t mpu;    /* set up by mpu6050_bringup(): measuring at 1 kHz, INT latched */
    hal_i2c_dev_t bmp;    /* HAL_I2C_DEV_INVALID if the BMP280 failed its bring-up */
    bmp280_calib_t calib; /* valid only if bmp != HAL_I2C_DEV_INVALID */
} sampler_config_t;

/* Sensor bring-up, supplied by main.c. Runs INSIDE the sampler task (core 1) before its loop, so
 * every interrupt it allocates (the I2C bus) lands on core 1. Fills *out; returns false if there is
 * no working MPU-6050 (the task then ends: no vibration). */
typedef bool (*sampler_boot_fn_t)(sampler_config_t *out);

/** Create the sampler task, pinned to APP_SAMPLER_CORE at APP_SAMPLER_PRIO. The task first runs
 *  `boot`, then installs the data-ready ISR itself, so both the I2C and the GPIO interrupt run on
 *  the task's core. Call once from app_main. Returns false if the task could not be created
 *  (out of memory at boot) or `boot` is NULL. */
bool sampler_task_start(sampler_boot_fn_t boot);

/** Wait up to `wait_ms` for the sampler's once-a-second report and log it (two lines) in the
 *  CALLING task. Call it from a low-priority task on the other core (app_main): logging takes
 *  milliseconds and must never run in the sampler. Returns true if a report was logged. */
bool sampler_report_log(uint32_t wait_ms);

/* ---- T15: bus handoff (learner's decision A, ADR-004) -------------------------------------------
 * The I2C bus has ONE user at a time, and these two calls move it between the tasks. Rule: whoever
 * owns the bus after the handoff configures the sensors. So the control task puts them into their
 * standby modes after sampler_park(), and the sampler puts them back into 1 kHz mode inside
 * sampler_resume(). Call both from the control task only. */

/** Ask the sampler to stop at the end of its current sample and wait up to `timeout_ms` for "parked".
 *  Returns true when parked: from then on the caller owns the bus and the sampler touches nothing but
 *  the watchdog (it feeds every APP_SAMPLER_PARK_WAIT_MS, learner's decision 2). Returns false if the
 *  sampler does not run or did not answer in time (the request is withdrawn; it keeps sampling). */
bool sampler_park(uint32_t timeout_ms);

/** Hand the bus back: the sampler sets the BMP280 to normal mode, re-enables the data-ready interrupt,
 *  calls mpu6050_set_active(), restarts its statistics and its loss counter (a standby gap is not a
 *  lost sample) and samples at 1 kHz again. Waits up to `timeout_ms`. Returns true if the sensors
 *  were set up without an error. */
bool sampler_resume(uint32_t timeout_ms);

/** T16: wait up to `timeout_ms` until the sampler has finished its sensor bring-up and runs its loop
 *  (after a deep-sleep wake the FSM goes straight to STANDBY, which parks the sampler). */
bool sampler_wait_ready(uint32_t timeout_ms);

/** The sensors as the boot set them up. NULL until the sampler has booted (or if it has no MPU). */
const sampler_config_t *sampler_config(void);

/** Copy the sampler's analysis state (its gravity estimate) into *out. Only while parked. */
void sampler_copy_analysis(analysis_t *out);

/** Count one I2C failure (and send the EVT_FAULT steps to the black box). For the current bus owner:
 *  the sampler itself, or the control task while the sampler is parked. */
void sampler_count_i2c_fault(void);
