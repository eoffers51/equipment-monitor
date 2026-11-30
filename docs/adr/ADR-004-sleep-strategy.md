# ADR-004: Power saving — timer-paced light sleep in standby, EXT1 deep sleep after 60 s

**Status:** Accepted
**Date:** 2026-11-03
**Deciders:** project-architect (proposed), learner (confirms in T15/T16)

## Context

§8: in standby the sampling rate drops to 10 Hz, the CPU sleeps between samples, the sensors go to their low-power modes (MPU-6050 cycle mode, BMP280 forced mode); after 60 s with nothing happening the device deep-sleeps with the sensors asleep, wakes on any button press and keeps the count of sleep cycles. During an alarm it never sleeps. §9: button → LED ≤ 50 ms in standby. Constraints discovered in the datasheets: the MPU-6050 cycle-mode wake rates are 1.25 / 5 / 20 / 40 Hz (no 10 Hz); the BMP280 forced conversion takes ≈ 6 ms; EXT1 deep-sleep wake needs RTC GPIOs (0–21) and the internal pull-ups survive only if the `RTC_PERIPH` domain stays on. ESP-IDF v6.0.2 deprecates `esp_sleep_enable_ext1_wakeup()` and `esp_sleep_get_wakeup_cause()` in favour of `esp_sleep_enable_ext1_wakeup_io()` and `esp_sleep_get_wakeup_causes()`.

## Decision

**Standby = a 100 ms cycle owned by the control task:** wake → trigger a BMP280 forced conversion → read the latest MPU-6050 accelerometer sample (MPU in cycle mode at **20 Hz**, accelerometer only, gyro and temperature off, data-ready interrupt disabled) → read the BMP280 → analysis / thresholds / FSM / LEDs → `esp_light_sleep_start()` with a timer wake for the rest of the 100 ms and GPIO wake (low level) on both buttons. The sampler task is parked (its notify wait times out every 100 ms and only feeds the watchdog while standby is active).

**Deep sleep:** the FSM's `SLEEP` state logs the event, puts the MPU to sleep (`SLEEP` bit) and the BMP280 to sleep mode, turns the LEDs off, **waits until both buttons are released**, increments the sleep-cycle counter in the black-box header (RTC RAM, ADR-002), arms EXT1 `ANY_LOW` on GPIO4 | GPIO5 with `esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON)` + `rtc_gpio_pullup_en()`, flushes the UART, and calls `esp_deep_sleep_start()`. After the wake-reset the boot code logs `ESP_RST_DEEPSLEEP`, the wake cause and the EXT1 pin mask, adds the WAKE entry, and the FSM starts in **Standby** (the waking press is consumed, not interpreted). Power-on or any other reset starts in **Normal (active)**.

## Options Considered

### Option A: timer-paced light sleep, 100 ms cycle, MPU cycle mode 20 Hz (chosen)
| Dimension | Assessment |
|---|---|
| Meets "10 Hz" | Exactly: the ESP32 samples every 100 ms; the MPU's 20 Hz internal rate only guarantees a sample ≤ 50 ms old |
| Button latency | GPIO wake ends the sleep immediately; wake ≈ 1 ms + 8 ms debounce + FSM ≈ 10–15 ms < 50 ms |
| Sensor modes | Both in their datasheet low-power modes as the spec names them |
| Complexity | Low: one loop, two wake sources |

**Pros:** deterministic rate; the sleeping and the sampling are one loop, easy to reason about and to log (`wake=TIMER` / `wake=GPIO`).
**Cons:** the MPU wakes twice as often as needed (µA-level cost); light-sleep wake latency adds to the button budget (measured in T15).

### Option B: MPU data-ready interrupt wakes the ESP32 (cycle mode 20 Hz or 5 Hz)
The rate would be 20 or 5 Hz, not 10; the GPIO ISR would have to be kept armed as a wake source; the BMP280 (no interrupt) still needs a timer. More wake-ups, less clarity.

### Option C: no light sleep, just `vTaskDelay(100)` in standby
Violates "the CPU sleeps between samples" (§8) and teaches nothing about sleep.

### Deep-sleep alternatives
- **EXT0** wakes on one pin only; two buttons need EXT1 (`ANY_LOW` is supported on the S3).
- **External 10 kΩ pull-ups** instead of keeping `RTC_PERIPH` on: equally valid; kept as a fallback in the BOM, chosen only if the meter shows the pin not at 3.3 V during deep sleep (T16).

## Trade-off Analysis

The spec's "10 times per second" and "cycle mode" cannot both be satisfied by the MPU alone, so the ESP32's timer defines the 10 Hz and the MPU's 20 Hz cycle mode only keeps the data fresh. Deep sleep with the waking button still held would wake the chip instantly (level-triggered `ANY_LOW`); waiting for release before sleeping is simpler and more honest than edge-detection tricks. Keeping `RTC_PERIPH` on costs a few µA, negligible next to the dev board's USB bridge and LDO.

## Consequences

- Alarm (any level ALARM) forces the active data path (1 kHz, no sleep); the standby cycle is left and the sampler re-armed. After acknowledge and return to Normal the device stays active until MODE is pressed.
- The 60 s idle timer restarts on every event (button, state change) and runs only in Standby.
- Logging while light-sleeping: the control task calls `uart_wait_tx_done()` through the HAL before each sleep so log lines are not cut.
- The data-ready GPIO interrupt must be disabled in standby (otherwise the MPU's 20 Hz would notify the parked sampler); re-enabled with `INT_ENABLE` when going active.
- Watchdog: paused during light sleep, gone in deep sleep (the wake is a reset); the sampler's standby timeout branch feeds it so the parked task is not reported as hung.
- Timestamps restart at 0 after a deep-sleep wake; the WAKE entry and the boot counter keep the black box readable (ADR-002).
- The sleep-cycle counter lives in the black-box header, so the CRC covers it and a power loss resets it to 0 together with the log (§8 only asks that deep sleep preserves it).

## Amendment 2026-11-30 (T15, learner's decisions)

- **Bus ownership (decision A):** the control task owns the I2C bus in standby; the sampler parks behind a handshake (`sampler_park()` / `sampler_resume()`, binary semaphore). Rule: *the new bus owner configures the sensors* (control → cycle/forced, sampler → active/normal on resume), so the bus never has two users.
- **Watchdog while parked (decision 2):** the parked sampler feeds on each 100 ms wait timeout; the stalled-sensor check moves to the control task, which feeds only after a complete standby pass.
- **Standby analysis window = 1 sample (100 ms)**, not 500 ms: the threshold counts a window as its whole length, so a 500 ms window turned one tap into 500 ms of exceedance (bench: taps left standby). With 1-sample windows a real exceedance needs 3 samples in a row (300 ms > 200 ms), the same §2 rule as in active mode.
- **BMP280:** each cycle reads the forced conversion started one cycle earlier and starts the next one, so no cycle waits for the 6.4 ms conversion (temperature is 100 ms old). The driver has one `bmp280_set_mode()` instead of `bmp280_forced_read()`.
- **UART:** no explicit flush; IDF v6.1 `esp_light_sleep_start()` suspends the console UART and resumes it after the wake (`ESP_SLEEP_AUTO_FLUSH_SUSPEND_UART`), so lines are delayed, not cut. This replaces the `uart_wait_tx_done()` consequence above.
- **Clock:** the control task's ms clock is `esp_timer` (corrected after light sleep); the FreeRTOS tick count is not (bench: IDF log stamps advanced 1.56 s over 28.1 s of standby).
- **Sleep only when idle:** the button tick pauses in light sleep, so the control task sleeps only when the decoder is idle (`button_decoder_idle()`), nothing is queued and no dump or state line is pending.
- **Blue off in standby** (deviation from §5): LEDC stops in light sleep (default `LEDC_SLEEP_MODE_NO_ALIVE_NO_PD`); `LEDC_SLEEP_MODE_KEEP_ALIVE` would need an RC_FAST clock running through every sleep. See docs/fsm.md.

## Amendment 2026-11-30 (T16)

- **LED pins keep their level in light sleep:** `CONFIG_ESP_SLEEP_GPIO_RESET_WORKAROUND=y` (default on the S3) switches every pin to an isolated sleep configuration; `hal_gpio_led_init()` now calls `gpio_sleep_sel_dis()` for each LED pin. Found on the bench in T16 (green showed 1-2 ms flickers instead of the 100 ms standby flash); T15's "green OK by eye" was wrong.
- **Deep-sleep entry** (`enter_deep_sleep()` in the control task): park the sampler if active → MPU `SLEEP` (0x40) + BMP280 sleep → LEDs off → wait for release → `sleep_cycles++` + SLEEP record → `hal_sleep_deep()`: clear ALL wake sources first (the light-sleep timer/GPIO wakes are still armed), `rtc_gpio_init` + pull-up on GPIO4/5, `RTC_PERIPH` ON, EXT1 ANY_LOW. Bench: GPIO4 = GPIO5 = 3.2 V (the board's 3V3 rail) in deep sleep, so the external 10 kΩ fallback is not needed.
- **WAKE record:** arg = EXT1 pin mask (0x10 ACK / 0x20 MODE), aux = sleep cycles. A very short MODE tap once gave `pins=0x00` (cause EXT1): the status register did not show the pin; a held press gives 0x20. Diagnostic only, no decision depends on it.
- **Wake press consumed:** `button_decoder_start_held()` at boot; a chord held at boot gives no HANG/CRASH either.
- **Boot after wake:** the control task waits for the sampler's bring-up (`sampler_wait_ready()`), then sends WAKE (→ STANDBY parks the sampler).

## Action Items
1. [x] T15: `mpu6050_set_cycle_mode(20 Hz)`, `bmp280_set_mode()` (instead of `bmp280_forced_read()`), `hal_sleep_light_until(deadline, wake_gpios)`, standby loop in the control task, latency log (see the amendment).
2. [x] T16: `SLEEP` state, wait-for-release, EXT1 arming, boot-time wake decoding, sleep-cycle counter.
3. [x] T16: meter check of the button pins during deep sleep (3.3 V expected); fallback to external pull-ups if not.
