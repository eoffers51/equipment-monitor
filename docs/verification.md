# Verification (T17)

Every §9 number, the §8 "never sleep during an alarm" rule and §1 "no loss over time", measured on the bench on 2026-12-04 (ESP32-S3 DevKitC-1 clone, IDF v6.1.1). Serial captures at 115200 baud with pyserial; opening the port resets the board, so every run starts at uptime 0.

Runs:

- **Soak 1 (active, 660 s, firmware before the resume fix):** 616 777 samples, 20 standby round trips, 94 active presses, 22 standby presses, 7 double presses (dump), ~23 alarms (vibration + one temperature), 1 temperature warning.
- **Resume check (120 s, final firmware):** 5 standby round trips after the 30 ms MPU clock-settle fix.
- **Standby alarm (130 s, final firmware):** MODE → standby, finger on the BMP280 → WARNING → ALARM → ACK. The capture ended at 130 s when the USB port disconnected, while still in ALARM_ACK.

The log's `I (ms)` stamp is the RTOS tick, which falls behind after light sleep (T15). The `t=` and `uptime_s=` values are the µs clock and are the real time.

| # | Requirement | Spec | Limit | Measured | Pass | Log line |
|---|---|---|---|---|---|---|
| 1 | Free heap does not decrease over 10 min | §9 | `free_heap` at 600 s = at 60 s | 372 916 = 372 916 (also 372 916 at 660 s) | ✅ | soak 1: `status: uptime_s=60 free_heap=372916 min_free_heap=372916` / `uptime_s=600 free_heap=372916 min_free_heap=372916` |
| 2 | Low-water mark stable | §9 | `min_free_heap` unchanged after 60 s | 372 916 in every status line, 10 s to 660 s | ✅ | same lines |
| 3 | Sample interval, steady active mode | §9 | 950 ≤ dt ≤ 1050 µs | 991 … 1003 µs over 585 one-second lines | ✅ | soak 1, worst: `samples=1001 lost=0 ... dt_min=994 dt_max=1003` |
| 4 | Sample interval after standby → active | §9 | 950 ≤ dt ≤ 1050 µs | before the fix 1051–1053 (18/20 resumes) and 4998 once; **after the fix 993 … 1001** (5/5 resumes) | ✅ after fix | resume check: `run: samples=61319 lost=0 i2c_err=0 no_int=0 temp_err=0 dt_min=993 dt_max=1001 ... resumes=5` |
| 5 | No sample lost | §1 | `lost` = 0 | 0 in all steady seconds; 4 in the one 4998 µs resume gap (old firmware); 0 after the fix | ✅ after fix | resume check, same `run:` line |
| 6 | No MPU I2C error / no missing INT | §1 | `i2c_err` = 0, `no_int` = 0 | 0 / 0 in every run (boot `no_int=1` fixed in T17, see below) | ✅ | soak 1: `run: ... i2c_err=0 no_int=0` |
| 7 | No BMP280 read error | §1 | `temp_err` = 0 | before the fix **4** (soak 1) and **10** (standby alarm run), always at 24.07–24.23 °C; **after the fix 0** over two passes through 24.15 °C (21.2 → 26.2 → 23.4 °C, 167 reads every second) | ✅ after fix | T18 check: `run: samples=89126 lost=0 i2c_err=0 no_int=0 temp_err=0 dt_min=991 dt_max=1001` |
| 8 | No queue drops | §1 | 0 | `drops=0 isr_drops=0 fifo_ovf=0` in all 640 lines | ✅ | soak 1: `control: tick ... isr_drops=0 fifo_ovf=0` |
| 9 | No watchdog / no reboot | §7 | none | one POWERON (the port open) per run, nothing else | ✅ | `rst:0x1 (POWERON)` only |
| 10 | Button → LED, active | §9 | ≤ 20 000 µs | max **8 385 µs** over 94 presses (7 663 … 8 385) | ✅ | soak 1: `btn ACK_PRESS t=381973 state=ALARM->ALARM_ACK lat_us=8385` |
| 11 | Button → LED, standby | §9 | ≤ 50 000 µs | max **7 693 µs** over 22 presses (7 656 … 7 693) | ✅ | soak 1: `btn ACK_PRESS t=154066 state=STANDBY->STANDBY lat_us=7693` |
| 12 | No sleep during an alarm | §8 | 0 `standby:`/`sleep:` lines between `-> ALARM` and the return to STANDBY | **0** lines from leaving standby (at WARNING, t=31.4 s) through ALARM (t=96.3 s) and ALARM_ACK (t=105.7 s) to the end of the capture (t≈142 s). Return to STANDBY not captured. | ✅ | standby alarm: `state STANDBY->WARNING ev=LEVEL_CHANGED(W) t=31378`, `standby: left, sampler resumed ok in 1990 us`, `state WARNING->ALARM ... t=96271`, then no `control: standby:` line |

## Notes

- **Row 4: resume fix.** After `mpu6050_set_active()` selects the PLL, the MPU switches clock source for a few ms. It made one interval of 1050–1051 µs at 2–6 ms and one of 1012–1013 µs at 17–20 ms, measured with a temporary per-resume log, 5 of 5 resumes. Each long interval had no short partner, so the sensor was slow, not the CPU. Fix (user's decision a): `mpu6050_set_active_clock()`, wait `MPU6050_CLOCK_SETTLE_MS` (30 ms) in the sampler after the handoff ack, then `mpu6050_data_ready_enable()`. The control task does not wait.
- **Row 6: boot `no_int`.** The INT pin was latched high before the edge ISR was armed, which gave one 100 ms timeout at boot (`samples=901 no_int=1`). Fix (user's decision a): one throw-away read right after the ISR is armed. After the fix the first second has `samples=1002 no_int=0`.
- **Row 7: BMP280 "errors" were a firmware bug (found in T18).** Raw `0x80000` is the result register's reset value, which the driver reports as `BMP280_ERR_NO_DATA`. With this chip's calibration it is also a real reading: 24.15 °C. The sampler counted every such reading as `temp_err`, and the standby cycle dropped it. Each error burst happened while the sensor passed through 24.07–24.23 °C (finger heating or cooling). Two hypotheses were ruled out first: a loose wire (wiggle test, 0 errors in 149 s) and skin on the pins (errors also came through plastic). Fix: after the first real result, `0x80000` counts as data, as `bmp280.h` already said. This is done in both `sampler_task.c` and `control_task.c`.
- **Row 12: standby never reaches ALARM directly.** A warning in STANDBY already leaves standby (T11 decision, docs/fsm.md), so the 100 ms light-sleep cycle stops at WARNING, before the alarm can start.
- **Not re-run on the final firmware:** the full 10-minute active soak. The final firmware changes only the resume path (30 ms wait, no heap use) and the boot read. The steady-state rows come from soak 1.
- **Vibration alarm and ACK.** The vibration alarm is not latched (T11), so it ends within about 50–450 ms after the shaking stops. In soak 1 only 1 of 24 ACK presses landed inside a vibration alarm. The temperature alarm stays on for seconds and was acknowledged in the standby run.
