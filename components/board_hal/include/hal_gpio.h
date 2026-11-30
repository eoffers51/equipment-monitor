#pragma once

/*
 * hal_gpio: plain GPIO pins. LED outputs (T03), the MPU-6050 data-ready edge (T07) and the two
 * button inputs (T10).
 * Pins arrive as plain int from main/board_pins.h, so no pin number lives in board_hal.
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/** Make `gpio` a push-pull output that starts LOW (LED off), with no pull-up/down and no interrupt.
 *  Returns ESP_ERR_INVALID_ARG for an invalid pin; the caller decides (main/ uses ESP_ERROR_CHECK). */
esp_err_t hal_gpio_led_init(int gpio);

/** Switch the LED on `gpio` on (HIGH) or off (LOW). Call hal_gpio_led_init() first.
 *  Returns the driver's error; the caller counts it (ADR-006), the HAL never aborts or logs. */
esp_err_t hal_gpio_led_set(int gpio, bool on);

/* ---- Buttons (T10, ADR-005) -------------------------------------------------------------------
 * Wired GPIO -> button -> GND with the internal pull-up, so a pressed button reads LOW. No GPIO
 * interrupt: the 1 kHz tick ISR samples them (ADR-005 option A). */

/** Make `gpio` an input with the internal pull-up on and no interrupt. */
esp_err_t hal_gpio_button_init(int gpio);

/** Read the raw levels of two inputs in one go (true = HIGH = released for a pull-up button).
 *  Safe to call from an ISR. */
void hal_gpio_button_read_both(int gpio_a, int gpio_b, bool *a_high, bool *b_high);

/* ---- Data-ready edge (T07, ADR-001) ------------------------------------------------------------
 * One rising-edge input whose ISR lives in IRAM, here in board_hal, because only board_hal may use
 * IRAM_ATTR. The ISR does three things: take a µs timestamp, count an overrun if the previous edge
 * is still pending, and wake one task with a task notification. Everything slow (the I2C read)
 * happens in that task. There is exactly one such input in this project, so the state is a single
 * static instance, not a handle. */

/* What the ISR has recorded. Read it with hal_gpio_edge_get(): the ISR writes it at any time. */
typedef struct {
    int64_t t_us;      /* µs since boot at the latest edge (taken first thing in the ISR) */
    uint32_t edges;    /* rising edges seen since hal_gpio_edge_start() */
    uint32_t overruns; /* edges that came while the previous one was still pending (not yet done) */
} hal_gpio_edge_t;

/** Make `gpio` an input with a weak pull-down and an IRAM rising-edge ISR that notifies
 *  `notify_task` (a FreeRTOS TaskHandle_t, passed as void * so this header needs no FreeRTOS).
 *  CALL IT FROM THE TASK THAT HANDLES THE EDGES: the GPIO ISR service is allocated on the core of
 *  the caller (esp_driver_gpio gpio.c:662 in v6.1.1), so that core runs the ISR.
 *  Call once. Returns ESP_OK, ESP_ERR_INVALID_ARG (NULL task, bad pin), ESP_ERR_INVALID_STATE
 *  (called twice / ISR service already installed), or another driver error. */
esp_err_t hal_gpio_edge_start(int gpio, void *notify_task);

/** Standby (T15): switch the data-ready interrupt off (`on` false) or back on. The handler and the
 *  record stay; edges while it is off are not seen and not counted. Turn it on BEFORE the MPU's
 *  INT_ENABLE (mpu6050_set_active), so the first rising edge is not missed: the pin is latched and
 *  never makes another edge until a read clears it.
 *  Returns ESP_OK, ESP_ERR_INVALID_STATE before hal_gpio_edge_start(), or the driver error. */
esp_err_t hal_gpio_int_enable(bool on);

/** Copy the ISR's record into `*out` as one consistent set (the ISR cannot run halfway through). */
void hal_gpio_edge_get(hal_gpio_edge_t *out);

/** The task has finished with the latest edge (its sample is read): clear "pending". An edge that
 *  comes before this call counts as an overrun. */
void hal_gpio_edge_done(void);
