#include "hal_sleep.h"

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_sleep.h"
#include "esp_timer.h"

#define GPIO_PIN_LIMIT 64

/* Every pin of the mask, LOW = pressed (buttons pull up, press to GND). */
static bool any_pin_low(uint64_t gpio_mask)
{
    for (int pin = 0; pin < GPIO_PIN_LIMIT; pin++) {
        if ((gpio_mask & (1ULL << pin)) != 0U && gpio_get_level((gpio_num_t)pin) == 0) {
            return true;
        }
    }
    return false;
}

/* Arm (or disarm) the light-sleep wake on every pin of the mask. Only a LEVEL can wake from light
 * sleep: the GPIO edge detector needs a clock, and the clocks are off. */
static void set_pin_wake(uint64_t gpio_mask, bool on)
{
    for (int pin = 0; pin < GPIO_PIN_LIMIT; pin++) {
        if ((gpio_mask & (1ULL << pin)) != 0U) {
            if (on) {
                (void)gpio_wakeup_enable((gpio_num_t)pin, GPIO_INTR_LOW_LEVEL);
            } else {
                (void)gpio_wakeup_disable((gpio_num_t)pin);
            }
        }
    }
}

uint32_t hal_sleep_light_until(int64_t deadline_us, uint64_t gpio_mask)
{
    /* 1. Too late or too close: do not sleep. The caller keeps its 100 ms grid (next deadline =
     *    this one + 100 ms), so one long pass costs one short gap, not a shifted rate forever. */
    const int64_t rest_us = deadline_us - esp_timer_get_time();
    if (rest_us < HAL_SLEEP_MIN_US) {
        return HAL_SLEEP_SKIPPED_SHORT;
    }

    /* 2. A pin already LOW would end the sleep in the same microsecond. Stay awake instead, so the
     *    button tick keeps running and the decoder can finish the press. */
    if (any_pin_low(gpio_mask)) {
        return HAL_SLEEP_SKIPPED_PIN;
    }

    /* 3. Two wake sources. Old ones from a previous call stay set in IDF, so each call sets both
     *    again: the timer to this deadline, the pins to LOW level. */
    (void)esp_sleep_enable_timer_wakeup((uint64_t)rest_us);
    set_pin_wake(gpio_mask, true);
    (void)esp_sleep_enable_gpio_wakeup();

    const esp_err_t err = esp_light_sleep_start(); /* both cores stop here ... and go on here */

    /* 4. Disarm the pins at once: between sleeps they are plain inputs again, as T10 set them. */
    set_pin_wake(gpio_mask, false);
    if (err != ESP_OK) {
        return HAL_SLEEP_REJECTED;
    }

    /* 5. The cause, as a bit per source (the plural, non-deprecated call; CLAUDE.md API notes). */
    const uint32_t causes = esp_sleep_get_wakeup_causes();
    uint32_t out = 0U;
    if ((causes & (1UL << ESP_SLEEP_WAKEUP_TIMER)) != 0U) {
        out |= HAL_WAKE_TIMER;
    }
    if ((causes & (1UL << ESP_SLEEP_WAKEUP_GPIO)) != 0U) {
        out |= HAL_WAKE_GPIO;
    }
    if ((causes & ~((1UL << ESP_SLEEP_WAKEUP_TIMER) | (1UL << ESP_SLEEP_WAKEUP_GPIO))) != 0U || out == 0U) {
        out |= HAL_WAKE_OTHER;
    }
    return out;
}

_Noreturn void hal_sleep_deep(uint64_t gpio_mask)
{
    /* 1. Only the buttons may wake us. The standby cycle left the timer and the light-sleep GPIO wake
     *    armed; with the timer still set, the "deep sleep" would end after a few milliseconds. */
    (void)esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);

    /* 2. In deep sleep the digital GPIO block is off, and its pull-up with it. The RTC IO block takes
     *    the pads over, with its own pull-up, which needs the RTC_PERIPH domain powered (ADR-004).
     *    Without a pull-up the pin floats and EXT1 may see a "LOW" that nobody pressed. */
    for (int pin = 0; pin < GPIO_PIN_LIMIT; pin++) {
        if ((gpio_mask & (1ULL << pin)) != 0U) {
            (void)rtc_gpio_init((gpio_num_t)pin);
            (void)rtc_gpio_pulldown_dis((gpio_num_t)pin);
            (void)rtc_gpio_pullup_en((gpio_num_t)pin);
        }
    }
    (void)esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);

    /* 3. Wake when ANY of the pins is LOW: a level, not an edge. */
    (void)esp_sleep_enable_ext1_wakeup_io(gpio_mask, ESP_EXT1_WAKEUP_ANY_LOW);

    esp_deep_sleep_start(); /* does not return */
}

void hal_sleep_wake_info(hal_wake_info_t *out)
{
    const uint32_t causes = esp_sleep_get_wakeup_causes();
    out->causes = 0U;
    out->ext1_pins = 0U;
    if ((causes & (1UL << ESP_SLEEP_WAKEUP_EXT1)) != 0U) {
        out->causes |= HAL_WAKE_EXT1;
        out->ext1_pins = esp_sleep_get_ext1_wakeup_status();
    }
    if ((causes & (1UL << ESP_SLEEP_WAKEUP_TIMER)) != 0U) {
        out->causes |= HAL_WAKE_TIMER;
    }
    if ((causes & (1UL << ESP_SLEEP_WAKEUP_GPIO)) != 0U) {
        out->causes |= HAL_WAKE_GPIO;
    }
    if (out->causes == 0U) {
        out->causes = HAL_WAKE_OTHER;
    }
}
