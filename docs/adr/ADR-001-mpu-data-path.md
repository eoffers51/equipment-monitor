# ADR-001: MPU-6050 data path — data-ready interrupt with per-sample reads

**Status:** Accepted
**Date:** 2026-11-03
**Deciders:** project-architect (proposed), learner (confirms in T07)

## Context

§1 requires 1000 accelerometer samples per second "using the data-ready interrupt or the FIFO", no sample lost without being counted, and §9 requires the interval between samples to deviate from nominal by ≤ 50 µs. The two sensors share one 400 kHz I2C bus with the BMP280 (≥ 50 Hz). The ESP-IDF v6.0.2 `i2c_master` driver is synchronous and cannot be called from an ISR. The learner already built a 1 kHz `gptimer` ISR → queue → task pipeline in the dental project, but has never used I2C or a sensor interrupt.

One MPU accelerometer read (register address + repeated start + 6 bytes) takes ≈ 81 bit times ≈ 200–300 µs at 400 kHz, i.e. 20–30 % of the bus at 1 kHz. A 6-byte read every 6th sample for the BMP280 adds ≈ 5 %.

## Decision

Use the **MPU-6050 data-ready interrupt** on `MPU_INT` (GPIO10, rising edge, ISR in IRAM) and read each sample individually from the data registers in a dedicated **sampler task** (core 1, high priority) woken by a task notification. The sensor's own clock defines the 1 kHz timing; the ESP32 only reacts. The ISR records `esp_timer_get_time()` and detects lost samples with a pending flag; the sampler counts I2C errors and resets the bus after repeated failures. The FIFO becomes stretch task S1.

## Options Considered

### Option A: Data-ready INT, one register read per sample (chosen)
| Dimension | Assessment |
|---|---|
| Complexity | Low: ISR of 5 lines, one blocking read per sample |
| Timing | Period = sensor clock (±1 % RC, or gyro-PLL); ISR timestamps show jitter directly, so §9 is measurable |
| Lost-sample detection | Trivial: INT arrives while the previous read is still pending → `lost++`; I2C timeout → `i2c_err++` |
| Learning value | Teaches interrupt → task hand-off, latency, bus budget, and why 1 kHz is "real time" on a 240 MHz chip |

**Pros:** every sample has a timestamp; simplest possible lost-sample rule; the same ISR gives the jitter measurement for free.
**Cons:** 1000 context switches per second (≈ 2–3 % CPU on core 1); a stalled read loses the next sample (counted, as the spec demands).

### Option B: FIFO, batch read every 10 ms
| Dimension | Assessment |
|---|---|
| Complexity | Medium: FIFO enable, count registers, overflow bit, burst reads of 60+ bytes, frame alignment after an overflow |
| Timing | Bus-efficient (one address per batch) but individual sample times are unknown; §9 jitter could only be inferred, not measured |
| Lost-sample detection | Only via the overflow flag (whole FIFO lost, 170 samples), not per sample |
| Learning value | Good second step once Option A works: shows batching and CPU-load trade-offs |

**Pros:** lowest CPU and bus overhead; tolerant to task latency.
**Cons:** hides exactly the real-time behaviour the project is meant to teach; alignment bugs after overflow are a classic beginner trap.

### Option C: `gptimer` 1 kHz polling of the data registers
Rejected outright: forbidden by §1 ("never by polling") and the ESP32 timer and the MPU clock drift against each other, so samples are periodically duplicated or skipped without the firmware noticing.

## Trade-off Analysis

The spec's hard numbers (≤ 50 µs deviation, count every lost sample) are observable with Option A and only estimable with Option B. The cost of A (context switches, bus occupancy ≈ 30 %) is well inside the budget of this chip and bus. The gyro stays powered in active mode so the MPU can use its PLL clock (CLKSEL = 1), which tightens the 1 kHz period from ±1 % to ≈ ±0.1 %; in standby the gyro is off anyway (ADR-004).

## Consequences

- The GPIO ISR service is installed from the sampler task so that the ISR runs on **core 1**, away from logging and the control task on core 0; interrupt latency is then a few µs and the ≤ 50 µs budget holds (measured in T07 and over 10 min in T17).
- A read that takes longer than 1 ms shows up as `lost` — this is wanted, it is how a bus problem becomes visible.
- The BMP280 is read by the same task every 6th sample (≈ 167 Hz) so both sensors are read sequentially and no bus mutex is needed.
- In standby (ADR-004) the data-ready interrupt is disabled and the control task reads the sensors itself at 10 Hz.
- FIFO (S1) can be added later behind the same `sampler` interface to compare CPU load.

## Action Items
1. [x] T06: MPU in PLL clock mode, DLPF on, `SMPLRT_DIV = 0`, ±2 g, verify 1 g at rest.
2. [x] T07: INT configured push-pull active-high, latched, cleared by any read; ISR + sampler task; stats line every second (`samples lost i2c_err dt_min dt_max read_max`).
3. [x] T17: 10-minute soak confirms `lost = 0`, `|dt − 1000| ≤ 50 µs` (after the amendment below; docs/verification.md rows 3–5).

## Amendment 2026-11-28 (T07 bench findings, user's decision)

What the T07 bench showed about the latched INT (push-pull, active high, `LATCH_INT_EN=1`, `INT_RD_CLEAR=1`):

1. **The pending flag cannot count lost samples.** While INT is latched high, new samples make no edge, so no ISR runs for them. Also, `edge_done()` clears a pending flag that a newer edge has already set. In experiment (a) (`vTaskDelay(2)` in the read path), 539 of 1001 samples/s were missing and the pending flag counted about 50. **Decision:** `lost` is counted in the sampler from gaps in the ISR timestamps: `lost += round(dt / 1000 µs) − 1`. The ISR's pending count stays in the stats line as `ovr` (a subset of `lost`). Re-run: `samples=461 lost=539`.
2. **A latch that is never cleared stalls the path.** At boot INT goes high before the ISR is enabled, and a failed read never clears it. After a 100 ms timeout the sampler does a recovery read (`no_int++`, data not used).
3. **Logging stays out of the sampler.** The sampler hands a once-a-second report to a 1-slot static queue (`xQueueOverwrite`), and app_main prints it on core 0. With `ESP_LOGI` in the sampler, `dt_max` was 4–5 ms.
4. **Core 1 for the I2C interrupt, plus `CONFIG_I2C_ISR_IRAM_SAFE=y`.** The I2C bus and the sensor bring-up run inside the sampler task, so the I2C interrupt is allocated on core 1. The IRAM option was what fixed the 510–630 µs reads (shared flash cache): `read_max` is now ≈ 370–410 µs.
5. **The sensor clock is the reference.** This MPU runs at 1001.4 Hz (`dt_avg` 998.64 µs, +0.14 %), so a correct count is `samples ≈ 10⁶ / dt_avg`, not exactly 1000.

## Amendment 2026-12-04 (T17 soak, user's decisions)

The T17 soak found two start-up gaps in the data path. Both are fixed by the same rule: **prepare the sensor first, then start measuring.**

1. **Boot: clear the latch right after arming the ISR.** INT is already latched high when the edge ISR is armed (the MPU has been sampling since configure), so no edge comes until the 100 ms timeout and recovery read of item 2 in the T07 amendment. That showed up as `samples=901 no_int=1` in the first second. **Decision (a):** one throw-away read right after `hal_gpio_edge_start()`, then `hal_gpio_edge_done()`. It must come after arming: a read before it could let the latch close again unseen. Result: first second `samples=1002 no_int=0`. The recovery read stays as the fallback.
2. **Standby → active: let the clock settle before data-ready.** After `PWR_MGMT_1` selects the X-gyro PLL (the gyros were off in cycle mode), the chip changes clock source over a few ms and stretches the sample intervals made meanwhile. Measured with a temporary per-resume log, 5 of 5 resumes: one dt of 1050–1051 µs at 2–6 ms and one of 1012–1013 µs at 17–20 ms, then clean. The soak saw 1051–1053 µs in 18 of 20 resumes and once 4998 µs with 4 lost. None of the long intervals had a short partner, so the sensor was late, not the CPU. **Decision (a):** `mpu6050_set_active()` is split into `mpu6050_set_active_clock()` and `mpu6050_data_ready_enable()`. The sampler waits `MPU6050_CLOCK_SETTLE_MS` (30 ms) between them, *after* the handoff ack, so the control task is never held up. `set_active()` (both at once) stays for the recovery path in `control_task.c`. Result: 993–1001 µs, `lost=0` over 5 resumes.

Rejected: using the internal oscillator always (no switch, but the whole 1 kHz stream would be on a different clock and every number would have to be measured again), and leaving the first 25 ms after a resume out of the statistics (hides a real interval instead of removing it).
