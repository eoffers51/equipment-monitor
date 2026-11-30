#include "hal_sleep.h"

#include "driver/gpio.h"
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
