# Learning log

Measured numbers and control-question answers per task. Numbers come from the bench meter (`docs/measurements.jsonl` has every raw reading); answers are the learner's own words, written down by the coach after approval in chat.

## T01 Bench check without the MCU (2026-11-03, questions 2026-11-04)

### Measurements

Pull-ups, modules unpowered:

| Point | Measured | Note |
|---|---|---|
| GY-521 SDA–VCC, SCL–VCC | 3 MΩ, drifting | wrong method: the module's regulator sits in the VCC path |
| GY-521 SDA–SCL | 4.45 kΩ | two pull-ups in series → 2.22 kΩ each |
| BMP280 SDA–VCC, SCL–VCC | 10.0 kΩ, 10.0 kΩ | |
| Parallel on the shared bus | 1 / (1/2.22k + 1/10k) = **1.82 kΩ** | computed |

Rails, board on USB, nothing wired: 3V3 = 3.283 V, 5V = 4.683 V (the 5V pin loss is a parked question for T02).

SDA idle with both modules on 3V3 and GND only: GY-521 3.277 V, BMP280 3.279 V.

LEDs, each from 3V3 through its 100 Ω resistor, I = V_R / R:

| LED | R (Ω mode) | V_f | V_R | V_f + V_R | I |
|---|---|---|---|---|---|
| red | 98.99 Ω | 2.091 V | 1.177 V | 3.268 V | 11.9 mA |
| yellow | 98.96 Ω | 2.013 V | 1.256 V | 3.269 V | 12.7 mA |
| green | 98.98 Ω | 2.655 V | 0.614 V | 3.269 V | 6.2 mA |
| blue | 98.96 Ω | 2.790 V | 0.471 V | 3.261 V | 4.8 mA, lowest |

The green LED is an InGaN type (V_f 2.655 V instead of the classic 2.1 V), so it gets only 6.2 mA with 100 Ω. (3.28 − 2.655) / 0.012 A = 52 Ω → 56 Ω would give ≈ 11 mA. Decision: keep 100 Ω, a heartbeat may be dim.

Button (tactile, 4 pins, numbered 1 top-left, 2 top-right, 3 bottom-left, 4 bottom-right): 1-3 and 2-4 always connected; 1-2 open released, connected pressed. So four pairs close on press, not two as predicted. For wiring, GPIO and GND go to different sides, for example pins 1 and 2.

### Control questions

**1. Why does the GY-521's SDA idle voltage read slightly below 3.3 V although the pull-ups "go to VCC"?**
At idle no I2C device pulls SDA down (open-drain drivers only pull low, never high), so the only current through the pull-up is leakage into the sensor inputs and the meter. Measured 3.277 V against a 3.283 V rail: 5 mV / 2.22 kΩ ≈ 2.3 µA. The 5 mV is leakage, not a load. A visible drop below 3.3 V appears only when something pulls, for example SDA low during a transfer (≈ 0.4 V).

**2. Two pull-ups in parallel: what happens to the rise time on SDA, and when would that become a problem for 400 kHz?**
A larger pull-up charges the bus capacitance more slowly, so the rise time grows; a smaller (parallel) pull-up makes it faster. At 400 kHz a bit lasts 2.5 µs and I2C fast mode allows a rise time of at most 300 ns. With t_r ≈ 2.2 · R · C and C ≈ 100 pF: 1.82 kΩ → 400 ns, 10 kΩ → 2.2 µs, almost a full bit. Neither is strictly under 300 ns, but 1.82 kΩ works with short wires; 10 kΩ alone would not. The GY-521's 2.2 kΩ carries the bus.
*Correction 2026-11-10 (T04): the I2C spec defines t_r from 30 % to 70 %, so t_r = 0.847·R·C = 0.847 × 1.82 kΩ × 100 pF ≈ 154 ns, inside 300 ns (10 kΩ alone: ≈ 847 ns, still outside). 2.2·R·C (≈ 400 ns) is the 10→90 % rise time.*

**3. The spec wants a few mA per LED: why control the current and not the voltage, and what would 3.3 V directly on the blue LED do?**
An LED's voltage is almost constant (blue 2.79 V at 4.8 mA, red 2.09 V at 11.9 mA) while its current changes a lot with tiny voltage changes. So setting a voltage cannot set the brightness; setting the current can. The series resistor turns the fixed 3.3 V into a chosen current: I = (3.3 − V_f) / R. With 3.3 V directly on the blue LED the 0.5 V excess has nothing to drop across, the current is limited only by wiring and the chip, and the LED burns out.

## T02 Project skeleton, HAL shell, boot log (2026-11-06)

### Results

Build: `Project build complete`, 0 `warning:` lines, 51 components with `MINIMAL_BUILD` (138 before). Boot log: `SPI Flash Size : 16MB`, no 2 MB warning.

| Test | ROM line | IDF `reset_reason` |
|---|---|---|
| flash (auto-reset through EN) | `rst:0x1 (POWERON)` | `1 (POWERON)` |
| RST button | | `1 (POWERON)` |
| `esp_restart()` test line (removed after) | `rst:0xc (RTC_SW_CPU_RST)` | `3 (SW)` |

Prediction was `2 (EXT)` for the RST button; on the ESP32-S3 the EN pin resets the whole chip, so it reads as power-on (`ESP_RST_EXT` is "not applicable", `esp_system.h:27`).

Free heap: 401 260 bytes at boot and unchanged at 10 … 60 s (min_free_heap 401 244).

Dependency proof (`#include "driver/gpio.h"` in `analysis.c`):

| Run | Setup | Result |
|---|---|---|
| 1 | `main` does not require `analysis` | builds "clean": `analysis.c` not compiled |
| 2 | `main` has `PRIV_REQUIRES board_hal analysis` | `analysis.c:2:10: fatal error: driver/gpio.h: No such file or directory` |
| 3 | include removed | clean, 0 warnings |

### Control questions

**1. Why does `MINIMAL_BUILD` plus `PRIV_REQUIRES` make the dependency rule something the compiler enforces, not just a convention?**
Every dependency has to be declared on purpose; if we include something we didn't declare, the build fails at compile time. Mechanism: each component's include path (`-I` list) is only the core IDF set plus the components named in its own `REQUIRES` / `PRIV_REQUIRES`. A header from any other component is "not found", even if that component is built anyway. Run 2: `esp_driver_gpio` was in the build, but `analysis` had no `PRIV_REQUIRES esp_driver_gpio`, so `analysis.c:2:10: fatal error: driver/gpio.h: No such file or directory`. `MINIMAL_BUILD` adds the second half: without it, all components are built (138) and `main`, which lists no requirements, sees all of them; with it only `main` and what it asks for are built (51–52). A component nobody requires isn't compiled at all (run 1 built "clean" with the bad include), so `main` must list `analysis`. Limit: the core set (`esp_system`, `freertos`, `log`…) is visible everywhere, so a direct `esp_restart()` in `main` would compile; the grep check covers that.

**2. What is the difference between `CONFIG_FREERTOS_HZ=1000` and the 1 kHz sampling rate of the sensor — what does each clock drive?**
The FreeRTOS tick (`CONFIG_FREERTOS_HZ=1000`, an ESP32 timer interrupt) wakes tasks: it decides when a `vTaskDelay()` ends and when tasks take turns. The 1 kHz samples are driven by the MPU-6050's own clock (rate set in its registers); each new sample raises INT → GPIO10 interrupt → the interrupt wakes the sampler directly, without waiting for a tick. So with HZ=100 the sample rate would not change. HZ matters for delays: at 100 Hz one tick is 10 ms, and `pdMS_TO_TICKS(5)` = 5 · 100 / 1000 = 0 (integer division), so `vTaskDelay(0)` doesn't wait at all; at 1000 Hz it is 5 ticks (4–5 ms, the first tick is partial).

**3. Where does `esp_reset_reason()` get its information from, and why can a value differ between the chip's own reset register and what IDF reports?**
The ROM reads the chip's hardware reset register and prints it before any IDF code runs (`rst:0xc (RTC_SW_CPU_RST)`). `esp_reset_reason()` takes that hardware cause and adds a hint that IDF saved before the reset in an RTC register that survives a CPU reset (`RTC_RESET_CAUSE_REG`). A software restart, a panic and the task watchdog all end in the same hardware "software CPU reset" (0xc), so the register alone can't tell them apart; the hint can (`PANIC`, `TASK_WDT`, `INT_WDT`, `BROWNOUT`), and without a hint it is `SW` (`reset_reason.c:22-30`). The numbers also differ because IDF uses its own chip-independent enum: hardware 0xc = 12 → IDF 3 (SW); hardware 0x1 → IDF 1 (POWERON), which is why the EN pin / RST button show POWERON, not EXT.

## T03 Four LEDs: GPIO heartbeat + LEDC blue (2026-11-06)

### Results

Wiring checked on camera (LEDs in GPIO rows J1-17..20, 100 Ω on the GND side: GPIO → LED → R → GND, same current in either order) and by continuity: all four resistor rail ends beep to J1-22 GND.

Camera, 30 fps, 15 cycles: green period 1.000 s (mean 1.0017, min 0.999, max 1.032), on-time 506 ms mean (500–533, one frame = 33 ms). Red/yellow alternate, period 1.999–2.032 s. Blue sweep restarts every 1.999 s; about 60 % of the visible change in the first 0.5 s (prediction: most change at low duty; camera tone curve exaggerates it).

Meter on GPIO14 vs J1-22 GND (LEDC 5 kHz, 8 bit), ideal = 3.283 V × duty / 256:

| Duty | Ideal | With blue LED + 100 Ω | LED disconnected |
|---|---|---|---|
| 64 | 0.821 V | 0.7856 V | 0.8109 V |
| 128 | 1.642 V | 1.5781 V | |
| 255 | 3.270 V | 3.148 V (below 3.20–3.40) | 3.254 V |

The loaded readings are all about 4 % low. Removing the load fixed it, so the pin itself has resistance: (3.254 − 3.148) V / ((3.148 − 2.79) V / 100 Ω) = 0.106 V / 3.6 mA ≈ 29 Ω. T03 target for 255 is now "with the LED disconnected".

Resets: three RST presses, no LED lit (by eye; camera retake skipped).

### Control questions

**1. Why must the output level be written before the pin is switched to output mode, and what did the camera check in step 5 prove?**
A GPIO has an output latch (the value) and an output enable. If output is enabled while the latch still holds 1, the pin drives HIGH until the next call writes 0: a short LED flash. Writing the level first (latch = 0) and only then enabling output means the pin goes straight to LOW whatever the latch held before. Order A (output first) with latch = 1: LED on → off (flash); order B (level first): off → off. After a chip reset (POWERON — the RST button / EN pin, T02) the latch is already 0, so step 5 (three RST presses, no LED lit, checked by eye) proved the power-on path is dark, but not the case the order protects: a software, panic or watchdog reset, where the CPU restarts but the GPIO registers may keep an LED's old 1. That case comes back in T14 (red LED flash code after a fault reset).

**2. What does the meter actually measure on a 5 kHz PWM pin, and why would the reading be wrong if you measured across the LED instead?**
On a 5 kHz PWM pin the meter shows the average voltage: the pin is only ever 0 V or HIGH, but one period is 200 µs, far shorter than the meter's measuring time, so it averages to V_high × duty / 256. Measured: duty 64 → 0.7856 V, 128 → 1.5781 V, 255 → 3.148 V (with the LED; V_high ≈ 3.15 V under load, 3.254 V at 255 unloaded). Across the LED the HIGH level is not the pin voltage but the LED's V_f (≈ 2.79 V for the blue one), so the average becomes V_f × duty / 256: at duty 128 that is 2.79 × 128/256 ≈ 1.40 V instead of 1.58 V on the pin. That reading is about the LED, not the PWM output, and since V_f changes with current it would not even scale cleanly with duty.

**3. What limits the LEDC duty resolution at a given frequency on this chip?**
The LEDC counts ticks of its source clock (APB, 80 MHz), and one PWM period must hold 2^bits ticks. So the resolution is limited by the clock: max bits = floor(log2(f_clk / f_pwm)). At 5 kHz: 80 000 000 / 5000 = 16 000 ticks per period, 2^13 = 8192 fits and 2^14 = 16 384 doesn't → 13 bits max (we use 8). The second limit is the hardware counter width, 14 bits on the ESP32-S3 (`SOC_LEDC_TIMER_BIT_WIDTH`): at 100 Hz the clock would allow log2(800 000) ≈ 19.6 bits, but you still get only 14. So: higher frequency → fewer bits (clock limit); low frequency → capped at 14 bits (counter limit).

## T04 I2C bus at 400 kHz + address scan (2026-11-09/10)

### Results

Scan 0x08–0x77 (112 probes, prediction 112 / 2 ACK: correct): `found 0x68`, `found 0x76`, `2 device(s)` on every scan. One scan ≈ 19 ms: 0x68 is probe 96 and was logged 16 ms after the start → ≈ 0.17 ms per probe (probes run at a fixed 100 kHz in IDF v6.0.2).

Unplug test (BMP280 SDA pulled for 3 scans, prediction "1 device, +1 per scan, stays after replug": correct): `1 device(s)` and errors 0 → 1 → 2 → 3, back to `2 device(s)` with errors staying at 3, no reboot. Heap flat at 393344 (136 bytes less than before, used once at boot by the two device registrations).

ID reads at 400 kHz: MPU-6050 `who_am_i=0x68`; the "BMP280" module answered `id=0x60`, so it is a **BME280** (BMP280 = 0x58).

Meter, DC V vs GND, firmware running: SDA idle 3.277 V, SCL idle 3.276 V (target 3.1–3.3 V; prediction "about 3.28").

### Control questions

**1. What does a device do electrically to ACK its address, and why can a probe of an empty address never damage anything?**
On the 9th clock the master lets go of SDA, and the addressed device pulls SDA LOW. LOW = ACK. Nobody ever drives SDA HIGH: only the pull-up resistors pull the line high, and each device can only pull it LOW or let go. So two outputs can never fight. At an empty address nobody pulls, SDA stays HIGH = NACK, and nothing happens. Even when a device pulls LOW, the current is limited by the pull-up:

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| Current when pulled LOW | V_rail / R_pull-up | 3.283 V / 1.82 kΩ (2.22 k ∥ 10.0 k, T01) | 1.8 mA (< 3 mA fast-mode sink limit) |

**2. Why do we not enable the ESP32's internal pull-ups on SDA/SCL here, and when would we have to?**
The modules already carry pull-ups (2.22 kΩ ∥ 10.0 kΩ = 1.82 kΩ, T01). The internal pull-up (≈ 45 kΩ) would sit in parallel with them, and a parallel resistor lowers the total R (faster rise, not slower). But it barely changes anything, so it is not needed:

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| Modules + internal | 1 / (1/1.82 k + 1/45 k) | | 1.75 kΩ (−4 %) |

We would have to enable it only if the bus had no pull-ups at all, because then SDA/SCL float and never go HIGH. Even then it is too weak for 400 kHz:

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| Rise time, internal only | 0.847 · R · C (30→70 %, I2C spec) | 0.847 × 45 kΩ × 100 pF | ≈ 3.8 µs ≫ 300 ns (fast mode), > 1000 ns (standard mode) |

So without module pull-ups the right fix is external resistors (≈ 2.2–4.7 kΩ). The internal one is only a stop-gap for a short, slow bus.

**3. What is the worst-case time one `hal_i2c_read_regs` of 6 bytes can block, and where does that number come from?**
A healthy read: 9 bytes on the wire (addr+W, reg, addr+R, 6 data) × 9 clocks = 81 clocks × 2.5 µs (400 kHz) ≈ 0.2 ms. The worst case is not the 20 ms timeout, because the driver uses `xfer_timeout_ms` for each wait, not once per call: bus lock (`i2c_master.c:1008`), command wait (`:535`), done event (`:582`), about 3 × 20 = 60 ms. After an earlier timeout the driver also clears the bus first, which can busy-wait up to 50 ms (`:679-681`, `:86-95`), so up to ≈ 110 ms.

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| Healthy read | bytes × 9 × t_clk | 9 × 9 × 2.5 µs | ≈ 0.2 ms |
| Worst case | waits × timeout + bus clear | 3 × 20 ms + 50 ms | ≈ 110 ms |
| Samples missed at 1 kHz | t_block × 1 kHz | 60–110 ms × 1/ms | 60–110 (must be counted, §1) |

It stays well inside the 1 s hang budget of §7, but at 1 kHz it means lost samples.

## T05 BME280: ID, calibration, max-rate temperature (2026-11-10)

### Results

Chip: `id=0x60`, so the module sold as BMP280 is a **BME280** (same temperature path). Calibration of this chip: dig_T1=27984, dig_T2=26460, dig_T3=50 (datasheet example: 27504 / 26435 / −1000). Read back: `ctrl_meas=0x27 config=0x00` (osrs_t ×1, osrs_p ×1, normal mode; t_sb 0.5 ms, filter off).

Datasheet ODR (BME280, humidity skipped):

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| t_measure, typical | 1 + 2·T_os + (2·P_os + 0.5) | 1 + 2 + 2.5 | 5.5 ms |
| ODR, typical | 1000 / (t_measure + t_sb) | 1000 / (5.5 + 0.5) | 166.7 Hz (≥ 150 Hz ✅) |
| t_measure, max | 1.25 + 2.3·T_os + (2.3·P_os + 0.575) | 1.25 + 2.3 + 2.875 | 6.425 ms |
| ODR, worst case | 1000 / (t_max + t_sb) | 1000 / 6.925 | 144.4 Hz (still ≈ 3× the 50 Hz of §1) |

Measured: `reads/s` 166 / 167 (task every 6 ms: 1000 / 6 = 166.7), no_data 0, err 0, 23.2 °C at rest. Finger on the chip: 23.28 → 26.72 °C in 13 s (+3.44 °C), falling back afterwards. Heap flat at 389896 (task stack + control block 3448 B, once); stack_free_min 1464 of 3072 B.

Meter in temperature mode (read off the display): 21.5 °C with the probe in the air next to the module (sensor 23.23 °C, +1.73 °C); 23.0 °C with the probe on the BME280 chip (sensor ≈ 23.2 °C, +0.2 °C ✅). The chip sits about 1.5 °C above the room air: heat from the ESP32 board and/or self-heating from measuring 166 times per second.

Host tests (`host_test/`, MinGW gcc, `-std=c11 -Wall -Wextra -Werror`): 7 tests, 0 failures.

### Control questions

**1. In the integer compensation, which intermediate product would overflow a 32-bit signed integer if the raw value and `dig_T2` were at their limits, and how does the reference code avoid it?**
The first product in `var1`: ((adc_T >> 3) − (dig_T1 << 1)) × dig_T2. At the limits (adc_T = 1 048 575, dig_T1 = 0, dig_T2 = 32 767) it is above INT32_MAX:

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| Bracket at the limits | (adc_T >> 3) − (dig_T1 << 1) | 131 071 − 0 | 131 071 |
| Product at the limits | bracket × dig_T2 | 131 071 × 32 767 | 4 294 836 225 ≈ 2 × INT32_MAX → overflow |
| Bracket, my chip at raw 520 000 | 65 000 − 2 × 27 984 | | 9 032 |
| Product, my chip | 9 032 × 26 460 | | 238 986 720 (fits) |

The reference avoids it by making the number small **before** multiplying: the shift right by 3 drops bits below the sensor's resolution, and subtracting dig_T1 (a factory offset close to the chip's real raw values) leaves only a small difference. Then `>> 11` scales the product down. var2 does the same: it squares the small difference (adc_T >> 4) − dig_T1 and shifts `>> 12` before multiplying by dig_T3. This works because dig_T1 matches the real chip; at arbitrary limit values it would still overflow.

**2. Why did the datasheet ODR come out higher than "reads per second" could ever need, and what does reading faster than the ODR give you?**
We chose the fastest settings on purpose: minimum oversampling (osrs_t ×1, osrs_p ×1) and the minimum standby time (t_sb 0.5 ms), so one cycle is only 5.5 + 0.5 = 6 ms → 166.7 Hz. But temperature changes slowly, because the chip and its board have thermal mass. My finger needed 13 s for +3.44 °C:

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| ODR (typ) | 1000 / (t_measure + t_sb) | 1000 / (5.5 + 0.5) | 166.7 Hz (§1 needs ≥ 50 Hz) |
| Samples during the finger rise | t × ODR | 13 s × 166 | ≈ 2160 |
| Change per sample | ΔT / samples | 3.44 °C / 2160 | ≈ 0.0016 °C |

So 166 Hz is far more than the signal needs. Reading faster than the ODR gives the old value again, because the next measurement is not finished yet: no new information, only extra bus traffic and power.

**3. Why does the BMP280 have no data-ready pin, and what does that mean for how the sampler task will read it later?**
The BMP280 (and my BME280) was designed for phones and wearables, where pin count and power matter most, and for weather/altitude signals that change slowly (CQ2: about 0.0016 °C per sample). So Bosch lets the host decide the timing instead of signalling with an interrupt. Reading at any moment is safe, because a burst read gets one complete measurement.
For the sampler this means the task **polls on a timer**: it does not know when a new measurement is ready. The two clocks (task 6 ms, sensor ≈ 6 ms) are independent, so **some reads repeat** the old value (or a new one is skipped). That is acceptable for temperature. The MPU-6050 is different: it has an **INT pin** (GPIO10) that says exactly when each new sample is ready, so the 1 kHz vibration path **uses the interrupt** (T07, §1) and never repeats or misses a sample without counting it.

## T06 MPU-6050: wake, 1 kHz config, gravity check (2026-11-28)

### Results

Toolchain: moved to Linux, ESP-IDF **v6.1.1**, board on `/dev/ttyACM0`.

Boot log: `mpu6050: who_am_i=0x68`, then read back `pwr_mgmt_1=0x01 config=0x01 smplrt_div=0x00 accel_config=0x00` (PLL with X gyro, DLPF_CFG 1, divider 0 → 1 kHz, ±2 g).

**Raw readings, six positions** (median of 2–3 s at rest, 10 Hz poll):

| Position | x | y | z | mag (raw) |
|---|---|---|---|---|
| flat, chip up | ≈ +480 | ≈ −150 | +19200 | 1.17 g ❌ |
| chip down | +432 | +988 | −14118 | 0.86 g ❌ |
| edge +x | +16956 | +62 | +3646 | 1.059 g |
| edge −x | −15750 | −123 | +1448 | 0.966 g |
| edge +y | +826 | +16278 | +2621 | 1.007 g |
| edge −y | +1154 | −16437 | +2314 | 1.016 g |

Flip test: if z had a scale error (× 1.17), chip down would give −19170; with an offset (+2800) it would give −13584. Measured −14118, so it is an **offset**.

**Two-point calibration** (offset = (up + down) / 2, sensitivity = (up − down) / 2):

| Axis | Offset | Calculation | Sensitivity | Error |
|---|---|---|---|---|
| x | +603 (+0.037 g) | (16956 − 15750) / 2 | 16353 | −0.2 % |
| y | −80 (−0.005 g) | (16278 − 16437) / 2 | 16358 | −0.2 % |
| z | **+2541 (+0.155 g)** | (19200 − 14118) / 2 | 16659 | +1.7 % |

The z offset is about twice the datasheet's typical ±80 mg. **Deviation:** the magnitude check passes only after subtracting the offsets in software (`APP_MPU_OFFSET_X/Y/Z` in `app_config.h`); the driver stays raw.

**Corrected magnitude:**

| Position | mag (median, range) | 1.00 ± 0.10 g |
|---|---|---|
| flat | 1.013 (1.003…1.023); corrected z ≈ 16600, \|x\| ≈ 40, \|y\| ≈ 100 | ✅ |
| edge +x | 1.003 (0.998…1.008) | ✅ |
| edge −x | 1.001 (0.991…1.010) | ✅ |
| edge +y | 0.999 (0.996…1.003) | ✅ |
| edge −y | 0.998 (0.995…1.003) | ✅ |

Tap test: peak **1.474 g** (> 1.3 g ✅). About 8 taps in 9 s, but only 1 of 86 polled samples went above 1.3 g: polling at 10 Hz misses most short events, which is why T07 uses the data-ready interrupt.

Lint: clang-tidy, 0 findings in project code (2 in IDF's FreeRTOS headers, `misc-header-include-cycle`).

### Control questions

**1. With DLPF_CFG = 1 the gyro output rate is 1 kHz; what would the sample rate have been with DLPF_CFG = 0 and SMPLRT_DIV = 0, and why does the accelerometer not care?**
8 kHz. The accelerometer is always 1 kHz.

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| sample rate | gyro output rate / (1 + SMPLRT_DIV) | 8 kHz / (1 + 0) | 8 kHz |
| accelerometer output rate | fixed | | 1 kHz |

At 8 kHz the same accelerometer sample would just be output about 8 times in a row: no new data, only 8× the reads and interrupts.

**2. What is the LSB-per-g figure at ±2 g, and how does it change the overflow risk in the RMS calculation later?**
16384 LSB/g (32768 / 2 g). The sum of squares doesn't fit in an int32:

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| LSB per g | 32768 / 2 | | 16384 |
| x² + y² + z², worst case | 3 × (−32768)² | 3 × 1 073 741 824 | 3 221 225 472 > INT32_MAX (2 147 483 647) |
| 50-sample window at 1 g | 50 × 16384² | | 13 421 772 800 |

The smallest range gives the most counts per g, so the biggest squares. The sums need `int64_t`.

**3. Why choose the gyro PLL as the clock source when the project only uses the accelerometer in active mode?**
The PLL is more stable than the internal oscillator. The 1 kHz samples are timed from this clock, so with an unstable clock the sample interval jitters and can break the §9 limit of 50 µs.

## T07 Data-ready interrupt → sampler task, jitter, lost samples (2026-11-28)

### Results

INT setup read back at boot: `int_pin_cfg=0x30 int_enable=0x01` (active high, push-pull, latched, cleared by any read; DATA_RDY_EN).

**Meter on GPIO10:**

| Situation | Formula | Calculation | Meter |
|---|---|---|---|
| Only the 10 Hz poll clears INT (prediction ≈ 3.3 V) | duty × V_high | 0.99 × 3.2 V = 3.17 V | 3.2 V (a first 2.9 V was bad probe contact) |
| GY-521 VCC pin, LDO in / out | | | 3.2 V, 3.2 / 3.2 V |
| Normal 1 kHz run (prediction 0.15 V) | t_high = V / V_high × 1000 µs | 0.51 / 3.2 × 1000 | 0.51 V → 159 µs |

V_high is the GY-521's own supply (3.2 V), not 3.3 V. ISR → read start is `lat_avg` = 12 µs, so INT clears ≈ 147 µs into the read. Estimate: 12 + 97 µs driver overhead + 3 bytes × 22.5 µs ≈ 177 µs → the meter is −10 %, within ±30 %.

**60 s run** (62 stats lines):

| Item | Target (amended) | Measured | |
|---|---|---|---|
| samples | 10⁶ / dt_avg ± 1 = 1001.4 ± 1 | 1001 … 1002 | ✅ |
| lost / i2c_err / no_int | 0 | 0 / 0 / 0 | ✅ |
| dt_min … dt_max | ≥ 950 … ≤ 1050 µs | 994 … 1001 µs | ✅ |
| read_max | < 500 µs | 343 … 409 µs (avg ≈ 300) | ✅ |
| free heap | flat | 383812 from 10 s to 60 s | ✅ |

| Quantity | Formula | Calculation | Result |
|---|---|---|---|
| MPU sample rate | 10⁶ / dt_avg | 10⁶ / 998.64 µs | 1001.4 Hz |
| Clock error | (rate − 1000) / 1000 | 1.4 / 1000 | +0.14 % |

**Problems found on the bench and how they were fixed** (most of them predicted or explained by the learner first):

| Seen | Cause | Fix |
|---|---|---|
| 10–13 wake-ups/s with only the poll; `dt_min` ≈ 999 | latched INT: one edge per clear; a poll burst that straddles a new sample clears twice | — (expected) |
| `samples=0 no_int=10` from boot | INT went high before the ISR was enabled: no edge ever | recovery read on every 100 ms timeout |
| `dt_max` 4–5 ms | `ESP_LOGI` inside the sampler | report through a 1-slot static queue, printed by app_main on core 0 |
| `read_max` 450–630 µs, slowest read always 5–6 ms after the print | the shared flash cache (moving the I2C interrupt to core 1 alone did not help) | `CONFIG_I2C_ISR_IRAM_SAFE=y` → read_max ≈ 370 µs |

**Loss experiments:**

| Experiment | Measured | |
|---|---|---|
| (a) `vTaskDelay(2)` in the read path | pending flag: samples 461, `lost` 38–70. After counting dt gaps: `samples=461 lost=539`, `samples=462 lost=541` (sum ≈ 1001) | ✅ amended |
| (b) SDA → GND ≈ 3.3 s | `i2c_err` 7–9 /s (32 total), `no_int` 7–9 /s, about 3 bus resets; `samples=1002` in the first full second after removal | ✅ amended |
| (c) INT wire pulled ≈ 3 s (prediction: no_int 10, samples 0, recovers) | `no_int=10`, `samples=0`, recovery in the 2nd second. Contact bounce on pull/reinsert: dt_min 78 / 206 / 394 µs, `ovr` up to 12 | ✅ |

Not done: optional DBG square wave. Lint: clang-tidy, 0 findings in project code.

### Control questions

Skipped at the learner's request on 2026-11-28; still to be answered in the learner's own words.

## T08 Analysis: dynamic RMS, temperature mean, blue load LED (2026-11-29)

### Results

Host tests: 19 pass (12 new in `test_analysis.c`), `-std=c11 -Wall -Wextra -Werror`.
50 Hz sine, 1000 LSB: RMS 705.7 LSB (expected 707.1, −0.2 %), 43 mg; same with +16384 DC.
Mutation check: without seeding, the first window of a still board reads 908 mg.

| Item | Target | Measured | |
|---|---|---|---|
| vib_rms_mg at rest (15 s) | ≤ 10 | 5–6 (max window 7) | ✅ |
| vib_rms_mg shaking | ≥ 200 | windows 539 / 678 / 973 | ✅ |
| temperature at rest | ±0.1 °C | 21.28–21.30 °C | ✅ |
| blue LED at rest / shaking | dark / bright | duty 0 / 255, seen "bright and steady" | ✅ |
| heap | flat | 380044 over 130 s | ✅ |

Prediction at rest: "about 10 mg, sensor noise is never zero" → 5–6 mg measured.
At rest with duty = rms × 255 / 400 the LED was faintly visible (duty 3) → noise floor:
duty = max(0, rms − 10) × 255 / 390. Spot-check: 38 → 18, 157 → 96, 125 → 75.
Taps: max 110 / 76 mg in one window. Typing on the table: 8–25 mg.
Open: sampler read_max rose to 441–497 µs (T07: 343–409), still < 500.

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T09 Thresholds: hysteresis + 200 ms qualification (2026-11-29)

### Results

Rule (checkpoint 1): every window adds its dt; a level changes when its timer is > 200 ms
(5th 50 ms window, 1st 500 ms standby window). Thresholds: vib 150/120, 300/250 mg;
temp ambient 21.3 °C + 3/+2, +6/+5 → 24.3/23.3, 27.3/26.3 °C.
Host tests: 17 threshold tests (36 total) pass; 20 ms spike at 3000 mg → no change,
250 ms → ALARM at 201 ms. Mutations (>=, no reset, off = on) each caught.

| Item | Target | Measured | |
|---|---|---|---|
| taps | 0 level lines | 0 (taps max 29–42 mg) | ✅ |
| 1 s shake | NORMAL->(WARNING->)ALARM, then down | NORMAL->WARNING->ALARM->WARNING->NORMAL | ✅ amended |
| last above → ALARM | 200–250 ms | 106574 → 106774 = 200 ms | ✅ |
| finger: up | WARNING > 24.3 °C | 24.54 °C (ALARM at 27.32, peak 28.46) | ✅ |
| finger: down | NORMAL only < 23.3 °C | ALARM->WARNING 26.25, WARNING->NORMAL 23.29 | ✅ |

Prediction for the shake: NORMAL->ALARM, ALARM->WARNING, WARNING->NORMAL.
The way down was right (WARNING for one window, 49 ms); the way up went via WARNING
because the shake started softly.
Open: sampler read_max 512 µs once (median 437) — over T07's 500 µs limit.

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T10 Tick ISR + button decoder + latency instrumentation (2026-11-29)

### Results

Design (ADR-005 amendment): 4-slot pending FIFO, quiet-rule edge stamp, chord marks the
MODE press used. Host tests: 20 decoder tests (56 total) pass; 4 mutations each caught.
Prediction for a double press: MODE_PRESS, MODE_PRESS, MODE_DOUBLE → matches.

| Item | Target | Measured | |
|---|---|---|---|
| 20 ACK | 20 ACK_PRESS | 20 | ✅ |
| 20 MODE singles | 20 PRESS + 20 SHORT | 20 + 20 (PRESS→SHORT 396–454 ms) | ✅ |
| 10 doubles | 10 DOUBLE, 0 SHORT | 10 DOUBLE, 20 PRESS, 0 SHORT | ✅ |
| MODE 2.5 s | 1 LONG | 1 LONG, 2000 ms after the press | ✅ |
| chords | 2 s nothing / 4 s HANG / 7 s CRASH | ~1 s nothing; 3.8 s and 6.0 s HANG; 6.7 s CRASH | ✅ |
| lat_led_us | ≤ 12 000 | 7019–7032 (lat_us 7000) | ✅ |
| drops | 0 | isr_drops 0, fifo_ovf 0 | ✅ |
| green LED | every press | 20 of 20 (watched) | ✅ |
| ISR | < 5 µs idle, < 20 µs with a send (amended) | 3.2–3.4 / 8.4–9.4 (once 17.3) | ✅ amended |

ISR from flash: 27–65 µs → whole tick path to IRAM (linker fragments,
CONFIG_GPIO_CTRL_FUNC_IN_IRAM) → 3.2 µs.
The first 4-minute run was unclear (chords pressed with ACK late); retested group by group.
Open: sampler read_max up to 552 µs.

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T11 Device FSM and LED patterns on paper (2026-11-29)

### Results

`docs/fsm.md`: 6 × 10 transition table (60 cells, 19 state changes, 18 diagram arrows),
conventions (start in SLEEP = "not running", input logging outside the FSM,
STANDBY ⇒ level NORMAL), 5 edge cases, 6 × 4 LED table, overlays, Mermaid diagram.
Prediction: MODE_SHORT in ALARM → (b) stay in ALARM, "standby sleeps the CPU,
alarm needs instant response" → matches the table.
Learner's decisions: MODE_SHORT ignored in WARNING too; a warning in STANDBY goes active;
the alarm is not latched; ACK in STANDBY restarts the idle timer; yellow off in ALARM_ACK.
Headers: `monitor_fsm.h` (action bits = execution order), `indicator.h` (indicator_t keeps
the press and reset-code timestamps: deviation from the TASKS.md signature).
Host build with both stubs: 56 tests pass, 0 warnings; no esp_/FreeRTOS in either component.

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T12 FSM + indicator implementation, integration, button latency (2026-11-29)

### Results

monitor_fsm: const [state][event] table + [state][level] table for LEVEL_CHANGED; a `change`
flag so the all-zero cell means "ignored" (next = 0 would be NORMAL). indicator: patterns from
(now_ms - t0) % period; red alarm blink starts ON at ALARM entry; reset code 200/300 ms + 1 s
pause once (ADR-003); chord 3–6 s yellow, ≥ 6 s red. apply() is the only place actions take
effect; the state line is printed after the LEDs are set.
Host tests: 41 FSM (X-macro list of the 35 cells + ignored grid + scenario) + 10 indicator,
107 total pass; mutations caught (next != 0 trap, extra cell, missing bit, red origin, pause).
Prediction for lat_us: (a) ≈ 7 ms like T10 → correct.

| Item | Target | Measured | |
|---|---|---|---|
| ACK in ALARM → red solid, lat_us | ≤ 20 000 µs, 20 presses | n = 22, 7032–7062, avg 7050 | ✅ |
| FSM + apply + indicator cost | | ≈ 7050 − 7025 (T10) ≈ 25 µs | |
| state lines vs docs/fsm.md | match | 98 changes, all table cells; ALARM_ACK→ALARM once (new exceedance) | ✅ |
| MODE short ×2 | STANDBY, NORMAL | NORMAL→STANDBY→NORMAL, green slow (seen) | ✅ |
| finger on BMP280 | WARNING | temp 24.62 C → WARNING; stays WARNING after vib → NORMAL (worst level) | ✅ |
| red 5 Hz / solid, green 1 s / 2 s | camera | seen by eye; not measured (no camera, learner's decision b) | ✅ (b) |
| drops, isr_drops, fifo_ovf, led_err, lost | 0 | 0 in 222 lines | ✅ |
| control stack_free / free_heap | | 980 B / 377280 flat | |

Fault found: yellow and red dark while the log showed WARNING/ALARM with led_err=0 → software
ruled out; 3V3 jumper test → the LEDs were in backwards. Fixed on the bench.
Log stamp − t= is a constant 235 ms (log clock from boot, tick clock from scheduler start).

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T13 Black box in RTC RAM, dump on double press (2026-11-29)

### Results

blackbox: 532-byte store (header 16 + 64 × 8-byte records + CRC-16/CCITT-FALSE + pad), no hidden
padding (`_Static_assert`), checks magic → CRC → index; RESTORED = boot + 1, FRESH = wiped.
hal_rtcmem: 600-byte `RTC_NOINIT_ATTR` buffer at 0x50000034 + 52-byte culprit struct at 0x50000000
(T14). The control task is the only writer after boot; I2C faults come via EVT_FAULT (1st, 10th,
20th … error). Dump from a copy of the store, 2 lines per loop pass, header in a pass of its own.
Host tests: 14 blackbox (CRC check value 0x29B1, ring wrap, noise, flipped byte, head = 200, sleep
counter, parts = full dump), 121 total pass; mutations caught (CRC over itself, count 65, boot++ not sealed).
Prediction for the power loss: CRC fails first → wrong, magic fails first (checked first, 1 in 2³²).
Prediction for the RST press: tap keeps the log, a hold loses it → wrong, both lose it.

| Item | Target | Measured | |
|---|---|---|---|
| sizeof RTC struct | ≤ 600 | 532 at 0x50000034 | ✅ |
| (a) esp_restart (amended) | RESTORED + old entries + RESET 3 | `RESTORED count=15 boot=2`, #0–#14 boot 1, #15 `RESET 3 (SW)` | ✅ |
| (a) count | ≤ 64 | 20 | ✅ |
| (b) RST press (amended) | FRESH, only RESET 1 | `FRESH (magic)`, #0 `RESET 1 (POWERON)` | ✅ |
| (b) USB 10 s | only RESET 1 | dump boot=1, nothing from before | ✅ |
| (c) flipped byte 100 | FRESH (crc) | `FRESH (crc)` after esp_restart | ✅ |
| (c) without it | RESTORED | `RESTORED count=5 boot=2` | ✅ |
| lat_us | ≤ 20 000 µs | 7671–7729 (T12: ≤ 7062; +0.6 ms bitwise CRC at 160 MHz) | ✅ |
| dump pass | press mid-dump ≤ 20 ms | 8 lines: 49 ms → 2 lines: 6.96 ms; 7 + 7 + 0.7 ≈ 15 ms | ✅ |
| drops, led_err | 0 | 0 | ✅ |
| control / sampler stack_free | | 996 / 1808 B | |

RST finding: every RST press and every RTS EN-low pulse (1–500 ms) gave `FRESH (magic)`, with the
magic found as 0xEEFD4CFE ± a few bits (16–19 of 32 bits off), not 0 and not a faded magic. EN low
powers RTC memory down like a power loss. TASKS.md (a), (b) and CQ2 amended (decision A).
Dump time: 16 lines in 87.6 ms on the 115200 baud UART (≈ 5.5 ms per line) → chunked dump.

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T14 Task watchdog, fault simulation, reset-cause flash code (2026-11-29)

### Results

TWDT from IDF's own init (CONFIG_ESP_TASK_WDT_INIT=y, option a: no hal_wdt_init): 1 s, panic,
idle tasks not watched. `hal_wdt_subscribe_self()` (no name argument: the TWDT uses the FreeRTOS
task name) and `hal_wdt_feed()`. Sampler feeds only after a good data-ready read (recovery reads
and failed reads never feed); control feeds once per loop pass and in the deep-sleep stub's
wait-for-release loop. ISR hook `esp_task_wdt_isr_user_handler()` in hal_wdt.c keeps only the task
names (the piece after "\n - "), joined by ',', into the RTC culprit struct; no IRAM_ATTR (TWDT
interrupt flags 0, cache on). Boot maps names to RESET aux bits (sampler 0x1, control 0x2, other
0x8000). `hal_sys_reset_was_fault()` (PANIC, INT_WDT, TASK_WDT, WDT, BROWNOUT, CPU_LOCKUP; option b)
starts the T12 flash-code overlay. Hang = `while (1) {}` with interrupts on, crash = `abort()`.
Prediction (INT wire pulled, recovery reads succeed): the watchdog fires because recovery reads do
not feed; if they fed, it would never fire and the stalled sensor would go unnoticed → correct.

| Item | Target | Measured | |
|---|---|---|---|
| Hang (chord ≈ 4 s) | ≤ 1.0 s, culprit control | 997 ms and 995 ms, `RESET 6 (TASK_WDT) culprit=control aux=0x0002` | ✅ |
| Hang flash code | 6 | 6 (pin-change log: on 200 / off 300 ms, done at t0 + 4000 ms) | ✅ |
| Crash (chord ≈ 7 s) | abort, RESET 4 | `abort() was called ... on core 0`, `RESET 4 (PANIC)` | ✅ |
| Crash flash code | 4 | 4 (done at t0 + 3000 ms; first flash 18 ms short) | ✅ |
| INT wire pulled | culprit sampler | ≈ 0.95 s, `RESET 6 (TASK_WDT) culprit=sampler aux=0x0001` | ✅ |
| Wire back | runs normally | samples 1001/s, lost 0 | ✅ |
| 10 min soak | 0 triggers, lost 0 | 635 lines: 0 triggers, lost 0, i2c_err 0, heap 380924 flat | ✅ |
| esp_restart / RST / POWERON | no flashes | RESET 3 / RESET 1 (FRESH) / RESET 1: no flashes | ✅ |
| lat_us | ≤ 20 000 µs | 7647–7691 | ✅ |
| control / sampler stack_free | | 1692 / 2416 B | |

INT test: with the wire out the chip reboots in a loop (subscribe at 432 ms, trigger at 1432 ms,
every boot) until the wire is back; boot 7 then ran normally. "Tasks currently running" showed
IDLE0/IDLE1 for the INT test (sampler blocked) and control/sampler for the hang (control spinning):
the watchdog catches both "busy forever" and "waiting forever".
Two chords aimed at 4 s ran past 6 s (crash instead of hang): release on yellow works.

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T15 Standby: 10 Hz, sensor low-power modes, light sleep (2026-11-30)

### Results

Learner's decisions: A (the control task owns the I2C bus in standby; the sampler parks behind a
handshake, "the new bus owner configures"), 2 (the parked sampler feeds the watchdog on each 100 ms
wait timeout), standby window 1 sample = 100 ms instead of 500 ms (TASKS.md amended), blue off in
standby (deviation from §5: LEDC stops in light sleep). Code by Claude on request.
MPU cycle mode: INT_ENABLE 0 → PWR_MGMT_1 0x08 → PWR_MGMT_2 0x87 → PWR_MGMT_1 0x28; back: PWR_MGMT_2 0
→ PWR_MGMT_1 0x01 → INT_ENABLE 1. BMP280: each cycle reads the forced conversion started one cycle
earlier and starts the next. Light sleep until the next 100 ms boundary (absolute deadline), GPIO
LOW-level wake on GPIO4|5, only when the button decoder is idle.
Predictions: lat_us in standby (b) "7 ms + up to 100 ms" → measured 7.66–7.72 ms (CQ3 material);
LEDs in standby "green normal, blue dark" → green normal (after the LED fix), blue dark.

| Item | Target | Measured | |
|---|---|---|---|
| MPU cycle mode | pwr_mgmt_1=0x28 pwr_mgmt_2=0x87 | 0x28 / 0x87 on every entry | ✅ |
| BMP280 | mode=forced | ctrl_meas=0x25 err=ESP_OK | ✅ |
| Rate | cycles/s=10 ± 1 | 10 in 97/97 standby lines | ✅ |
| Wake causes | TIMER ≈ 10/s, GPIO on every press | TIMER=10; GPIO 29/30 (1 press in the awake time) | ✅ |
| lat_us, 20 ACK presses in standby | ≤ 50 000 µs | max 7 720 | ✅ |
| Green in standby | 2.00 ± 0.1 s | 100 ms ON / 2000 ms period (pin log), by eye OK | ✅ |
| Shake in standby | ALARM < 1 s, samples=1000, no sleep lines | NORMAL->ALARM 577 mg; samples=1001/1002; no standby lines | ✅ |
| Taps in standby (100 ms window) | no level change | 20/20 stayed STANDBY (500 ms window: tap 7/9 left) | ✅ |
| 10 toggles | lost ≤ 2 per transition, i2c_err=0 | lost=0 ×10, i2c_err=0 | ✅ |
| Resume time | | 2.13–2.28 ms | |
| CPU awake in standby | | 1.56 s of 28.1 s ≈ 5.5 % (RTOS tick vs esp_timer) | |

lost=0 (not 1–2) because the sampler restarts its dt baseline on resume. dt_max 1049–1050 µs in the
first second after each resume (else ≤ 1001): one long interval, at the §9 limit; check in T17.
Debugging: green looked dark in standby → watched 0 flashes → no-sleep build still dark → pin-write
log showed 100/2000 ms correct → the green LED was loose (hardware). Touching the BMP280 gave one
I2C fault (temp_err=8 in one second), not a firmware fault. Control stack_free 700 B (was 972).

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T16 Deep sleep after 60 s, button wake, sleep-cycle count (2026-11-30)

### Results

Code by Claude on request. Deep-sleep entry (control task): park the sampler if active → MPU SLEEP
(PWR_MGMT_1 0x40) + BMP280 sleep → LEDs off → wait for both buttons released → sleep_cycles++ and
SLEEP record → hal_sleep_deep(): clear all wake sources (the standby timer was still armed), RTC
pull-up on GPIO4/5, RTC_PERIPH on, EXT1 ANY_LOW. Boot after the wake: RESET 8, then WAKE(pin mask,
cycles), FSM WAKE → STANDBY; a button held at boot is consumed (button_decoder_start_held, chord too).
Idle timer 60 s in STANDBY, restarted by every button event.
Prediction (GPIO4 in deep sleep): not given.

| Item | Target | Measured | |
|---|---|---|---|
| Idle → SLEEP | 60 ± 1 s | 60.006 / 60.001 / 60.004 s | ✅ |
| ACK wake | reset 8, EXT1, pins=0x10, cycles=1 | exactly that | ✅ |
| Cycle count | 1, 2, 3 | 1, 2, 3 | ✅ |
| MODE wake | pins=0x20 | 0x20 (1 s press); one very short tap gave 0x00 | ✅ |
| MODE hold | SLEEP within 1 s after release | MODE_LONG t=22541, SLEEP t=26305 right after release (held 5.8 s) | ✅ |
| Dump across the sleep | before + SLEEP + RESET 8 + WAKE | SLEEP 0 1, RESET 8, WAKE 32 1, STATE STANDBY | ✅ |
| GPIO4 / GPIO5 in deep sleep | 3.3 ± 0.1 V | 3.2 / 3.2 V (the 3V3 rail) | ✅ |
| GPIO11–14 in deep sleep | 0.0 ± 0.1 V | 0 V | ✅ |
| After wake | STANDBY, no MODE action | "held at boot: mode=1 (consumed)", STANDBY; next MODE tap → NORMAL | ✅ |

Debugging: green in standby showed "2 double flashes" (before and after a deep sleep). Cause: IDF
isolates every pin in light sleep (CONFIG_ESP_SLEEP_GPIO_RESET_WORKAROUND), so the LED only lit in the
1-5 ms awake moments. Fix: gpio_sleep_sel_dis() on the LED pins → one clean flash every 2 s.
Correction to T15: its "green 2.00 s by eye OK" was these flickers; T15's green item passes only now.

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T17 10-minute soak: jitter, heap, latency table, alarm never sleeps (2026-12-04)

### Results

Full table with log lines: `docs/verification.md`.

- Soak 1 (660 s): heap 372 916 flat (60/600/660 s), steady dt 991–1003 µs, latency active 7 663–8 385 µs (94), standby 7 656–7 693 µs (22).
- Found: every standby→active resume gave one dt of 1051–1053 µs (once 4998 µs, 4 lost). Diagnostic log: +51 µs at 2–6 ms and +13 µs at 17–20 ms after the PLL switch, no short partner → the sensor, not the CPU. Fix (my choice a): 30 ms clock settle before data-ready → 993–1001 µs, lost 0 (5 resumes).
- Found: boot `no_int=1` (latched INT before the ISR was armed). Fix (my choice a): one throw-away read after arming → first second 1002 samples, no_int 0.
- Standby alarm (temperature): standby left at WARNING, 0 sleep lines through ALARM and ALARM_ACK.
- Open: BMP280 `temp_err` 4 and 10 while touching the module (loose contact?). Vibration alarm too short to ACK by hand (not latched).
- Prediction: "very low, pass": right for steady state, wrong after a resume.
- Full 10-min soak not repeated on the final firmware (my decision).

### Control questions

Deferred to the end of the project (learner's decision, 2026-11-29).

## T18 Final review + documentation (2026-12-04, in progress)

### Results

- Fresh clone of 37a678e: `set-target` + `build` with 0 warnings, `run_tests.sh --clean` 129 tests 0 failures (prediction "builds clean": right).
- clang-tidy: 0 findings in project code. The 7 remaining `misc-header-include-cycle` warnings are all in ESP-IDF's own `freertos/esp_additions/include/freertos/idf_additions.h` (FreeRTOS.h ↔ idf_additions.h), not in this repo; justified, not fixed.
- Found and fixed: the BMP280 "read errors" (verification row 7) were raw `0x80000` = 24.15 °C counted as "no data". Wiggle test (0 errors in 149 s) and plastic-vs-skin test ruled out wiring and skin; all bursts were at 24.07–24.23 °C. After the fix: 0 errors over two passes through 24.15 °C.
- README rewritten for the reviewer (spec §1–§9 → how → proof), ADR-001/002 amendments, action items ticked, TASKS.md commands for Linux, `.vscode/settings.json` untracked.
- Temperature thresholds now relative to a measured ambient (my request): mean of the first second after power-on, kept in RTC RAM (magic + inverted copy) across resets and deep sleep, only ever lowered (0.1 °C steps, in NORMAL). Why "only lowered": the first version learned 25.10 °C because the sensor was still warm from a finger test. Bench: `22.95 (measured)` → `22.65 (lowered)` → deep sleep → `22.65 (kept from power-on)`; yellow at 24.66 °C with ambient 21.62 (+3.04 °C). Fallback 21.30 °C outside 5–35 °C.
- Open: retrospective and all control questions (T07–T18), done separately (learner's decision).
