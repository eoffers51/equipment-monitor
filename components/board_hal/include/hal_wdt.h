#pragma once

/*
 * hal_wdt: the ESP-IDF task watchdog (TWDT), ADR-003.
 *
 * IDF starts the TWDT itself before app_main (CONFIG_ESP_TASK_WDT_INIT=y) with the sdkconfig.defaults
 * values: 1 s timeout, panic on timeout, idle tasks not watched (user's decision 2026-11-29, option a).
 * So there is no hal_wdt_init(): a second esp_task_wdt_init() would only fail with ESP_ERR_INVALID_STATE.
 *
 * Rule (feed on success): a subscribed task calls hal_wdt_feed() only after it has done its job, not
 * just because its loop ran. One timer covers all subscribed tasks; it restarts only after EVERY one of
 * them has fed, so a single silent task is enough to make it fire.
 */

#include "esp_err.h"

/** Subscribe the CALLING task to the task watchdog. From now on it must call hal_wdt_feed() at least
 *  once per second, until it ends. The watchdog names it by its FreeRTOS task name.
 *  Returns ESP_OK, ESP_ERR_INVALID_STATE if the TWDT is not running (CONFIG_ESP_TASK_WDT_INIT off),
 *  ESP_ERR_INVALID_ARG if the task is already subscribed, ESP_ERR_NO_MEM if the entry could not be
 *  allocated (boot only). */
esp_err_t hal_wdt_subscribe_self(void);

/** Feed the watchdog for the calling task: "I have done my job since the last feed".
 *  Returns ESP_ERR_NOT_FOUND if the calling task is not subscribed (a wiring mistake). */
esp_err_t hal_wdt_feed(void);
