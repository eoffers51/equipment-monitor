#include "hal_tick.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"

#define HAL_TICK_RESOLUTION_HZ 1000000U /* 1 count = 1 µs */
#define HAL_NS_PER_US 1000U

static gptimer_handle_t s_timer;
static hal_tick_cb_t s_cb;
static void *s_cb_arg;

/* Written by the ISR, read by a task. Each is one aligned 32-bit word: a single load/store, so a
 * reader never sees half an update. The max reset is done with the spinlock (read + clear as one step). */
static volatile uint32_t s_ticks;
static volatile uint32_t s_isr_max_cycles;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/* The driver's own ISR handler is in IRAM (CONFIG_GPTIMER_ISR_HANDLER_IN_IRAM=y, the default) and
 * calls this from it. IRAM_ATTR here, and the whole call chain in IRAM too (hal_time_now_us,
 * hal_gpio_button_read_both + CONFIG_GPIO_CTRL_FUNC_IN_IRAM, and the linker fragments of
 * button_decoder and main): from flash the ISR took 27-65 us instead of a few, because every
 * cache miss waits for the SPI flash (T10 checkpoint 3, measured). Not cache-SAFE: while the flash is
 * being written the tick is held back for those few ms, which never happens in normal operation. */
static IRAM_ATTR bool on_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *user_ctx)
{
    (void)timer;
    (void)edata;
    (void)user_ctx;
    /* CPU cycle counter: 240 cycles per µs, so short ISRs can be timed to a few ns. */
    const uint32_t c0 = (uint32_t)esp_cpu_get_cycle_count();
    const bool woke = s_cb(s_cb_arg);
    const uint32_t cycles = (uint32_t)esp_cpu_get_cycle_count() - c0; /* unsigned: right across a wrap */

    s_ticks++;
    portENTER_CRITICAL_ISR(&s_lock);
    if (cycles > s_isr_max_cycles) {
        s_isr_max_cycles = cycles;
    }
    portEXIT_CRITICAL_ISR(&s_lock);
    return woke;
}

esp_err_t hal_tick_start(uint32_t period_us, hal_tick_cb_t cb, void *arg)
{
    if (s_timer != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (cb == NULL || period_us == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    s_cb = cb;
    s_cb_arg = arg;

    const gptimer_config_t cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = HAL_TICK_RESOLUTION_HZ,
        .intr_priority = 0, /* let the driver pick a low level (1..3) */
    };
    esp_err_t err = gptimer_new_timer(&cfg, &s_timer);
    if (err != ESP_OK) {
        return err;
    }

    /* Auto-reload in hardware: the counter jumps back to 0 AT the alarm, so the period never drifts by
     * however long the ISR takes to start. */
    const gptimer_alarm_config_t alarm = {
        .alarm_count = period_us,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    const gptimer_event_callbacks_t cbs = {.on_alarm = on_alarm};
    err = gptimer_set_alarm_action(s_timer, &alarm);
    if (err == ESP_OK) {
        err = gptimer_register_event_callbacks(s_timer, &cbs, NULL);
    }
    if (err == ESP_OK) {
        err = gptimer_enable(s_timer); /* allocates the interrupt on this core */
    }
    if (err == ESP_OK) {
        err = gptimer_start(s_timer);
    }
    return err;
}

void hal_tick_get_stats(hal_tick_stats_t *out)
{
    portENTER_CRITICAL(&s_lock);
    const uint32_t max_cycles = s_isr_max_cycles;
    s_isr_max_cycles = 0U;
    portEXIT_CRITICAL(&s_lock);

    out->ticks = s_ticks;
    out->isr_max_ns = (uint32_t)(((uint64_t)max_cycles * HAL_NS_PER_US) / esp_rom_get_cpu_ticks_per_us());
}
