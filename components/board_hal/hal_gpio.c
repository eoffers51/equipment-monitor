#include "hal_gpio.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"

esp_err_t hal_gpio_led_init(int gpio)
{
    /* T03 step 2: level first, then output mode. gpio_set_level() also rejects an invalid pin
     * number before the shift below could use it. */
    const esp_err_t err = gpio_set_level((gpio_num_t)gpio, 0U);
    if (err != ESP_OK) {
        return err;
    }

    /* gpio_config() instead of gpio_reset_pin(): reset_pin turns the pull-up ON (gpio.c:471 in
     * v6.0.2), and an LED output needs neither pull. Every field is named, so nothing is left to
     * a default by accident. */
    const gpio_config_t cfg = {
        .pin_bit_mask = (uint64_t)1U << (unsigned)gpio, /* one bit per GPIO, 64-bit because the S3 has 49 */
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const esp_err_t cfg_err = gpio_config(&cfg);
    if (cfg_err != ESP_OK) {
        return cfg_err;
    }
    /* T16 (found on the bench): CONFIG_ESP_SLEEP_GPIO_RESET_WORKAROUND=y makes IDF switch EVERY pin to an
     * "isolated" sleep configuration (output off) during light sleep (sleep_gpio.c:122 / :418 in v6.1.1).
     * An LED pin then only drives while the CPU is awake: the 100 ms standby flash became one or two
     * millisecond flickers. Taking the pin out of that switch keeps its normal output level in light sleep. */
    return gpio_sleep_sel_dis((gpio_num_t)gpio);
}

esp_err_t hal_gpio_led_set(int gpio, bool on)
{
    return gpio_set_level((gpio_num_t)gpio, on ? 1U : 0U);
}

esp_err_t hal_gpio_button_init(int gpio)
{
    /* Internal pull-up (~45 kOhm, docs/pins.md): the pin idles HIGH, a press pulls it to GND. */
    const gpio_config_t cfg = {
        .pin_bit_mask = (uint64_t)1U << (unsigned)gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    return gpio_config(&cfg);
}

/* IRAM: called from the 1 kHz tick ISR. gpio_get_level() is in IRAM only with
 * CONFIG_GPIO_CTRL_FUNC_IN_IRAM=y (sdkconfig.defaults, T10). */
IRAM_ATTR void hal_gpio_button_read_both(int gpio_a, int gpio_b, bool *a_high, bool *b_high)
{
    /* gpio_get_level() only reads the input register: no lock, no blocking, fine in an ISR. */
    *a_high = gpio_get_level((gpio_num_t)gpio_a) != 0;
    *b_high = gpio_get_level((gpio_num_t)gpio_b) != 0;
}

/* ---- Data-ready edge (T07) ---------------------------------------------------------------------
 * Shared between the ISR and the task. A spinlock, not just `volatile`: t_us is 64 bits and the
 * S3 writes it as two 32-bit stores, so without the lock the task could read the new low half with
 * the old high half if the ISR hits between the two loads. Both sides run on the same core, so
 * the lock costs only a few cycles (it disables interrupts on this core while held). */
static portMUX_TYPE s_edge_lock = portMUX_INITIALIZER_UNLOCKED;
static hal_gpio_edge_t s_edge;
static bool s_edge_pending;
static TaskHandle_t s_edge_task;
static int s_edge_gpio = -1; /* the data-ready pin, for hal_gpio_int_enable() (T15) */

/* IRAM_ATTR: the code sits in internal RAM, so the ISR runs even while the flash cache is off (a
 * flash write) and never waits for a cache miss. Everything it calls must be in IRAM too:
 * esp_timer_get_time (CONFIG_ESP_TIMER_IN_IRAM=y), the FreeRTOS ISR calls (in IRAM by default).
 * NOT hal_time_now_us(): that wrapper is in flash. */
static void IRAM_ATTR edge_isr(void *arg)
{
    (void)arg;
    const int64_t now_us = esp_timer_get_time(); /* first, so the timestamp has the least jitter */

    portENTER_CRITICAL_ISR(&s_edge_lock);
    if (s_edge_pending) {
        s_edge.overruns++; /* the task has not finished the previous sample: this one is lost */
    }
    s_edge_pending = true;
    s_edge.t_us = now_us;
    s_edge.edges++;
    portEXIT_CRITICAL_ISR(&s_edge_lock);

    /* "Give" adds 1 to the task's notification count and makes it ready. If that task has a higher
     * priority than the one we interrupted, `woken` becomes pdTRUE and portYIELD_FROM_ISR switches
     * to it the moment the ISR returns, instead of at the next tick (up to 1 ms later). */
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_edge_task, &woken);
    portYIELD_FROM_ISR(woken);
}

esp_err_t hal_gpio_edge_start(int gpio, void *notify_task)
{
    if (notify_task == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    s_edge_task = (TaskHandle_t)notify_task; /* set before the ISR can ever run */

    /* Input with interrupts still OFF. Pull-down: the MPU drives the pin both ways (push-pull),
     * so the weak ~45 kOhm pull-down changes nothing in normal use; with the wire pulled out
     * (T07 experiment c) it holds the pin LOW instead of letting it float and make fake edges. */
    const gpio_config_t cfg = {
        .pin_bit_mask = (uint64_t)1U << (unsigned)gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&cfg); /* also rejects an invalid pin before the shift is used */
    if (err != ESP_OK) {
        return err;
    }

    /* Allocates the one shared GPIO interrupt ON THE CALLING CORE. ESP_INTR_FLAG_IRAM: the
     * service's dispatcher may run with the cache off, which is why edge_isr must be IRAM_ATTR. */
    err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (err != ESP_OK) {
        return err;
    }
    err = gpio_set_intr_type((gpio_num_t)gpio, GPIO_INTR_POSEDGE);
    if (err != ESP_OK) {
        return err;
    }
    /* Registers edge_isr for this pin and enables its interrupt on the service's core. */
    err = gpio_isr_handler_add((gpio_num_t)gpio, edge_isr, NULL);
    if (err == ESP_OK) {
        s_edge_gpio = gpio;
    }
    return err;
}

esp_err_t hal_gpio_int_enable(bool on)
{
    if (s_edge_gpio < 0) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Only the interrupt enable bit changes; the handler stays registered, so turning it back on
     * costs no allocation (§9: no malloc in the steady state). gpio_intr_enable() also routes the
     * interrupt to the core that installed the service, the sampler's core 1. */
    return on ? gpio_intr_enable((gpio_num_t)s_edge_gpio) : gpio_intr_disable((gpio_num_t)s_edge_gpio);
}

void hal_gpio_edge_get(hal_gpio_edge_t *out)
{
    if (out == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_edge_lock);
    *out = s_edge;
    portEXIT_CRITICAL(&s_edge_lock);
}

void hal_gpio_edge_done(void)
{
    portENTER_CRITICAL(&s_edge_lock);
    s_edge_pending = false;
    portEXIT_CRITICAL(&s_edge_lock);
}
