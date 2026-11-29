# Session log

Claude's handoff notes between sessions. This is separate from `docs/log.md`, which is the user's own learning log (measured numbers, answered control questions).
Keep **Current state** short and up to date. Add new entries at the top of **History**, 3–6 lines each.

## Current state
- **Control questions and start-of-task recall deferred to the end of the project** (user's decisions 2026-11-29): owed so far recall T11-start (T10 ISR 27-65 → 3.2 µs: what moved and why), T07 CQ1-4, T08 CQ1-3, T09 CQ1-3, T10 CQ1-4, T11 CQ1-3, T12 CQ1-3 (T08 CQ1 partly worked: sideways 50 mg → 1.2 mg, along z → 50 mg, conclusion sentence missing). Don't ask them per task or as recall; process them all after T18.
- **T09 closed** (2026-11-29). Next: **investigate sampler read_max** (512 µs once in the T09 bench, median 437; T07 343-409, T08 ≤497): hypothesis LEDC writes / control-task work on core 0 contending with the I2C read on core 1; first test DONE 2026-11-29 (60 s each, board at rest, same firmware ± LEDC write): A with LEDC read_max median 432 / p90 488 / max 518, read_avg 301; B without LEDC median 415 / p90 454 / max 485, read_avg 331 (higher!). Inconclusive: tails ~30 µs lower, average 30 µs higher → LEDC is at most a small part; run-to-run spread is as big as the effect. Source restored to the commit and the committed firmware reflashed. **Parked as open by the user (2026-11-29)**: next test = logic analyzer (SCL/SDA + INT on D2) to split bus time from software latency in the slow reads; do before T17. Now starting T10.
- **T12 closed** (2026-11-29). Next: **T13** (black box in RTC RAM, dump on double press). Control task (`main/control_task.c`): queue 10 ms → thresholds → worst level → `monitor_fsm` → `apply()` (only place actions take effect; bits from 0 up; LOG_EVENT stores the state line, printed after `refresh_leds()` so it stays out of lat_us) → `indicator_update()` every pass, pins written only on change. Stubs: SET_RATE_* / DUMP / SIMULATE_* only log (T13-T15); ENTER_DEEP_SLEEP = LEDs off, wait for both buttons released, `hal_sys_restart()` (→ BOOT → NORMAL) until T16. T13 hooks marked in code: `blackbox_add` in LOG_EVENT and for every button event in handle_button(). monitor_fsm: `fsm_cell_t {change, next, actions}` (zero cell = ignored), `s_level_table`. indicator_t has last_state/state_t0 (red ON at ALARM entry). Bench: lat_us max 7062 (n=22), 98 state changes all per fsm.md, all counters 0, control stack_free 980 / 3072. Camera items accepted by eye (user decision b, no camera). Explainer T12: https://claude.ai/artifact/TG86rEsofnNpgr3cLxMQJK. Hardware fault fixed by the user: yellow and red LEDs were in backwards.
- **T11 closed** (2026-11-29). Next: **T12** (FSM + indicator implementation). `docs/fsm.md` is the spec: 60 cells, conventions (fsm_init starts in SLEEP = "not running", BOOT/WAKE are its only exits; control task logs every button/level input before the FSM, LOG_EVENT = state change; invariant STANDBY ⇒ level NORMAL), learner's decisions (MODE_SHORT ignored in WARNING/ALARM/ALARM_ACK, warning in STANDBY → WARNING active, alarm not latched, ACK in STANDBY restarts idle timer, yellow off in ALARM_ACK). Headers: `monitor_fsm.h` (fsm_actions_t {from,to,actions}, action bits in execution order, LOG_EVENT bit 0, never-returning actions last), `indicator.h` (indicator_t holds green phase origin + reset-code start; `indicator_update(&ind, state, now_ms, load_duty, overlay{chord_held_ms})`: deviation from TASKS.md signature, explained). Stub .c files; NOT in the firmware build yet (MINIMAL_BUILD: T12 adds them to main PRIV_REQUIRES, then clang-tidy). T16 note: decoder must treat a button held at boot as "already held" (wake press consumed). Explainer T11: https://claude.ai/artifact/TimFkw8oFGdykc6iH8i22b. `run_tests.sh` fails inside an activated IDF shell (gcc "broken"): run it in a plain shell.
- **T10 closed** (2026-11-29). Next: **T11** (device FSM + LED patterns on paper). Buttons: `main/buttons.c` (1 kHz gptimer tick on core 0, tick path all in IRAM via IRAM_ATTR + linker.lf), `button_decoder` (ADR-005 + amendments: FIFO, quiet rule, ISR budget < 5 µs idle / < 20 µs with send), EVT_BUTTON → control task (toggles green on *_PRESS: TEMPORARY until T12, logs `btn X t= lat_us= lat_led_us=`, per-second `tick ...`). Measured: lat_led_us 7019-7032, ISR 3.2 idle / 8.4-9.4 with send. Explainer T10: https://claude.ai/artifact/VQppVHyu17WdFzypxiGGvd. Open: read_max up to 552 µs (logic-analyzer test before T17).
- **T08 closed** (2026-11-29). Explainer T08: https://claude.ai/artifact/ESZcAvug56MDJyVMF7BEqD (docs/explainers/T08.html). `analysis` API: `analysis_init(&a, rate, window_ms)`, `analysis_feed_accel(&a, int32 x,y,z)` (offset-corrected), `analysis_feed_temp`, `analysis_window_ready(&a, &res)` → rms_mg / rms_lsb / temp_mean_centi / n_accel / n_temp; float EMA α=1/256 seeded with first sample. `main/control_task.c` (core 0, prio 5, static 8-slot queue, `control_post` never waits, logs per 20 windows, sets blue duty with 10 mg noise floor). Bench: rest 5-6 mg, shake up to 973, heap 380044 flat, control stack_free 1044/3072. Open: sampler read_max 441-497 µs (rising since LEDC writes; test by skipping hal_ledc_set_duty). Host tests: `host_test/run_tests.sh` (19 pass).
- **Machine is now Linux**: board on `/dev/ttyACM0` (opening the port RESETS the board: capture after the user has placed it), ESP-IDF **v6.1.1** installed with eim (user chose "latest"). Activate: `source ~/.espressif/tools/activate_idf_v6.1.1.sh`, then `python $IDF_PATH/tools/idf.py ...` (the `idf.py` alias does not work in a non-interactive shell); clang-check additionally needs `export PATH=$IDF_PATH/tools:$PATH`. sdkconfig + build/ regenerated for v6.1.1. CLAUDE.md updated for Linux/v6.1.1 (host_test has no bash runner yet).
- `mpu6050` driver (components/mpu6050, REQUIRES board_hal): `mpu6050_init(dev, &who)` (ID 0x68 → 0x80 reset → 100 ms → 0x01, read back all 8 bits), `mpu6050_configure(dev, MPU6050_DLPF_184HZ, 0, MPU6050_ACCEL_2G)` (each write read back with reserved-bit masks), `mpu6050_read_setup(dev, &setup)`, `mpu6050_read_accel(dev, &x,&y,&z)` (6-byte burst, big-endian, int16). `MPU6050_ERR_READBACK` = ESP_ERR_NOT_FINISHED, `MPU6050_COUNTS_PER_G_2G` 16384. WHO_AM_I define moved out of app_config.h (done).
- **This GY-521 has a z offset of +2541 counts (+0.155 g)**; offsets x +603 / y -80 / z +2541, sensitivities 16353 / 16358 / 16659 (six-position test, docs/log.md). `APP_MPU_OFFSET_X/Y/Z` in app_config.h, subtracted in main/ only (driver stays raw).
- T07 data path: `main/sampler_task.c` (core 1, prio 10) runs `sensors_boot()` (I2C bus + both bring-ups, so the I2C interrupt is on core 1), installs the IRAM edge ISR (`hal_gpio_edge_*`), reads every sample, BMP280 every 6th, recovery read on 100 ms timeout, `lost` from dt gaps, `ovr` = ISR pending count; once-a-second report via 1-slot static queue printed by app_main (`sampler_report_log`). Only bus user after boot. `CONFIG_I2C_ISR_IRAM_SAFE=y`.
- clang-tidy (esp-clang 21 in v6.1.1): 0 findings in project code; 2 `misc-header-include-cycle` in IDF FreeRTOS headers (consider excluding that check in .clang-tidy).
- Explainer T06: https://claude.ai/artifact/BX9cUYAwnNMDJdo4RSczC4 (source docs/explainers/T06.html).
- The "BMP280" module is a **BME280** (id 0x60, BMP280 = 0x58). Calibration of this chip: dig_T1=27984, dig_T2=26460, dig_T3=50 (host tests use it).
- `bmp280` driver (components/bmp280): `bmp280_init(dev, &id)` (accepts 0x58/0x60), `bmp280_read_calib(dev, &calib)`, `bmp280_configure(dev, osrs_t, osrs_p, t_sb, filter, mode, &ctrl_meas, &config)` (reads back), `bmp280_read_raw_temp(dev, &adc_t)`. Errors: `BMP280_ERR_READBACK` (= ESP_ERR_NOT_FINISHED, stored values differ), `BMP280_ERR_NO_DATA` (= ESP_ERR_INVALID_SIZE, result registers still 0x80000).
- `bmp280_calc_temp_centi(calib, adc_t)` → int32 °C × 100, hardware-free (components/bmp280_calc).
- `host_test/` exists: 7 Unity tests in `test_bmp280_calc.c`, run by `host_test\run_tests.ps1`, built with `-std=c11 -Wall -Wextra -Werror`. Each later logic component adds its own test file and `test_main.c` entry.
- ADR-006 amendment: drivers may include `hal_i2c.h` and `hal_time.h` (`hal_time_delay_ms`) besides `esp_err.h` / `esp_log.h`.
- Logic-analyzer skill built (embedded-agents 0.3.0, claude-skills 59d8dcc): `la.py check / capture / i2c / timing / selftest`, D0=SCL D1=SDA, captures in `%LOCALAPPDATA%\logic-analyzer\equipment-monitor\`. sigrok-cli 0.7.2 installed (matches PulseView 0.4.2), analyzer found, bench-proven (claude-skills 84afd95). First capture 2026-11-10 (2 s, 8 MHz, T05 firmware): 333 × `S W76 FA Sr R76 xx xx 00N P`, 166.6 Hz, period 6.002 ms mean (5.951–6.055 ms, std 5.5 µs), 143.8 µs per read, SCL 400.0 kHz median (381–421 = ±1 sample at 8 MHz), 54/54 clocks, no anomalies; first read adc_T 0x7F000 -> 22.85 °C. Boot capture (claude-skills f7485ff, `--reset-port COM5`): reboot gap 426.7 ms, scan 0x08..0x77 = 112 probes in 17.2 ms at 100 kHz (IDF probe speed, confirms the hal_i2c.c:205 comment), ACK 0x68 + 0x76; then WHO_AM_I 0x68, id 0x60, soft reset B6, status 00 after 2.3 ms, 24-byte calibration (dig_T1/T2/T3 = 27984/26460/50, same as host test), config 00, ctrl_meas 27, readback 27 00, first temp read 9.1 ms later. Order matches bmp280.c:103/114/124/144/197/201/210. `timing` not bench-proven yet. The 104/129.5 µs period spread is the 6 ms temperature task (`xTaskDelayUntil`), NOT the §9 sample-jitter check: §9 (≤ 50 µs) needs a capture of the 1 kHz data-ready sampling (DBG pin, `la.py timing --period D2:r --nominal-us 1000`) once T07 exists. Open question for the user: raw 0x7F740 with the chip calibration gives 23.44 °C (driver formula, same as host test), not the 23.12 °C noted from the PulseView capture.
- Pins (from `docs/pins.md`): BTN_ACK GPIO4, BTN_MODE GPIO5, DBG GPIO6 (optional), SDA GPIO8, SCL GPIO9, MPU_INT GPIO10, LED green/yellow/red/blue GPIO11/12/13/14 (blue on LEDC). Both sensor modules on 3V3. All four LED resistors are 100 Ω.
- `hal_i2c.c` T07 notes: the error-counter race and the bus reset without the lock are moot while the sampler is the only bus user; revisit if another task (standby, T15) touches the bus.
- Measurement flow (user's request 2026-11-03): the coach reads the meter point by point and asks Save / Repeat / Cancel before logging; `meter-tech` is not used for multi-point runs. The MCP meter server does not decode temperature mode: the user reads the display.
- Parked recall: why the 5V pin reads 4.63–4.68 V (R010). Misconception to revisit: an ohmmeter across a pull-up on an LDO-powered board reads MΩ; measure SDA–SCL instead (R006).
- Plan exists: `TASKS.md` (T01–T18 + S1–S5; the coach ticks rows), `docs/pins.md`, `docs/bom.md`, `docs/adr/ADR-001…006`.
- Decisions to teach from: ADR-001 data-ready INT + per-sample read (FIFO is S1); ADR-002 black box in `RTC_NOINIT_ATTR` with CRC-16; ADR-003 `esp_task_wdt` 1 s, feed-on-success, culprit captured in the ISR hook, red LED flashes `esp_reset_reason()` times; ADR-004 100 ms light-sleep cycle in standby, MPU cycle 20 Hz, EXT1 deep sleep on GPIO4|5 with wait-for-release; ADR-005 1 kHz sampled two-button decoder, chord classified on release; ADR-006 board_hal / mpu6050 + bmp280 drivers / six host-tested logic components.
- Learner background to build on: Lesson 1.3 (components, Unity host tests, debounced button), Lesson 2.3 (superloop, `static const` config), dental curing light (gptimer 1 kHz ISR, shift-register debounce, ISR → queue → FSM task, reset-reason logging, power stage). New here: I2C, sensor registers, interrupts from a sensor, RMS/hysteresis, RTC RAM, task watchdog, light/deep sleep, LEDC.

## History

### 2026-11-29 — T12 (closed)
- Prediction lat_us: (a) ≈ 7 ms → correct (FSM + apply + indicator ≈ 25 µs; the 7 ms is the debounce). All checkpoints by Claude on request.
- Mutation runs: FSM (next != 0 trap, extra cell, missing bit) and indicator (red origin, no clear, no pause) all caught; found the missing UnitySetTestFile in the new FSM test file.
- Bench: yellow/red dark while the log said WARNING/ALARM with led_err=0 → software ruled out → 3V3 jumper test → LEDs in backwards (learner fixed). First run had 1 ACK only; second batch gave 22.
- User decision (b): camera items closed by eye + host tests. Log approved; committed + pushed 90fc8c4.

### 2026-11-29 — T11 (closed)
- Recall skipped; user extended the deferral to start-of-task recall questions (memory updated).
- Prediction MODE_SHORT in ALARM: (b) stay, reason in the learner's words (in fsm.md). Checkpoints 2-6 written by Claude on request; learner confirmed decisions 1-4 and chose yellow off in ALARM_ACK.
- Claude miscounted the diagram arrows (said 17, really 19 cells / 18 arrows) and corrected it. Log approved; committed + pushed 06e5fb2.

### 2026-11-29 — T10 (closed)
- All checkpoints by Claude on request; learner confirmed the cp1 design (FIFO, chord gives ACK_PRESS). ISR 27-65 µs from flash → IRAM → 3.2 µs (debugging lesson: same cache cause as T07).
- Bench: big 4-min run unclear; learner proposed retesting group by group → all items pass. Learner's holds run ~1.5-2× longer than counted. User decision A: ISR target amended. Log approved; committed + pushed 554d67c.

### 2026-11-29 — T09 (closed)
- All checkpoints written by Claude on request. Cp1 design: Rule B with strict > (learner's question A/B answered by Claude). Two wrong test expectations by Claude caught by the code (teachable: check the test first).
- Bench: taps 0 lines; shake NORMAL->WARNING->ALARM (200 ms after last first-above) ->WARNING (49 ms) ->NORMAL; finger 24.54↑/27.32↑/26.25↓/23.29↓. Learner's prediction: fall right, rise via WARNING. User decision A: TASKS.md T09 Verified amended. read_max 512 µs once: investigate next. Log approved; committed + pushed ddc6d3f.

### 2026-11-29 — T08 (closed)
- Cp3-5 written by Claude on request; bench passed (see docs/log.md T08). User decisions: 10 mg LED noise floor (TASKS.md amended), all CQs deferred to project end. Log entry approved; committed + pushed 1ac96ef.
- T07 CQs skipped again at the user's request. Prediction at-rest RMS: (c) ~10 mg ("sensor noise is never zero").
- Linux host-test runner `host_test/run_tests.sh` added (7/7 pass); CLAUDE.md updated.
- Checkpoint 2 tests written by Claude on request; open question to the learner: what breaks if the window also resets est[] (mutation 4 shows it).
- Learner found the integer-EMA trap (184/256 = 0, est stuck), chose float (option A) over Q8 fixed point. Checkpoint 1 written by Claude on request.

### 2026-11-28 — T07 (closed, CQs owed)
- Recall R030 skipped at the user's request (answer given; still due 2026-11-29).
- "Do it for me": `mpu6050_int_config()` (INT_PIN_CFG 0x30 = latched + any-read-clear, INT_ENABLE 0x01), 0x37/0x38 added to `mpu6050_setup_t` / boot log. Bench readback `int_pin_cfg=0x30 int_enable=0x01`. Register bits from rev 4.2 from memory (no PDF in the repo).
- Predictions: 0.33 V for 100 µs high (correct); ~3.3 V with only the 10 Hz poll. Meter: first 2.9 V (GPIO10, LDO legs 2.9/0/2.9, VCC 3.0 = bad probe contact), remeasured GY-521 VCC 3.2, LDO in/out 3.2/3.2, GPIO10 3.2 V → duty ≈ 99 % confirmed. Use V_high = 3.2 V in the step 1 latency formula. Lesson: repeat a surprising measurement before debugging it.
- Explainer T07: https://claude.ai/artifact/SrwxWx4KxPNorKdGmGTzno (loss simulator hidden until after the step 5 bench run).
- **Design issue for checkpoint 3 (don't reveal before the bench, it is close to CQ1):** with a latched INT there is no new edge while a read is pending, so experiment (a) won't raise `lost` (only dt doubles) and (b) can stick forever (a failed read never clears INT → no edge; the loop must read on a `no_int` timeout). TASKS.md (a)/(b) expectations likely need amending: ask the user. CQ4 premise "vTaskDelay(2) = 2–3 ms" is really 1–2 ms (hal_time.c:27-29): ask the user too.
- Checkpoint 2 ("do it for me"): IRAM `edge_isr` in hal_gpio (timestamp, overrun if pending, notify; spinlock for the 64-bit t_us), `hal_gpio_edge_start/get/done`, pull-down on INT; installed from the sampler task (core 1, prio 10). Bench with only the 10 Hz poll: wakeups 10-13/s, dt_max ~100 ms, no_int 4-7 (timeout = poll period, learner explained), dt_min 999 (poll burst straddles a new sample: learner explained "read clears it twice").
- Checkpoint 3 ("do it for me"): sampler reads 6 bytes between edge_get/done, BMP280 every 6th, i2c_err + bus reset after 10; temp_rate_task and the poll removed. Findings, each predicted/explained by the learner: (1) stuck at boot, samples=0 no_int=10 (INT latched before ISR enabled) → fix B, a recovery read on every timeout (also covers a failed read); (2) dt_max 4-5 ms from ESP_LOGI in the sampler → report via 1-slot static queue, printed by app_main on core 0; (3) read_max 450-630 µs, slowest read always ~5-6 ms after the print: moving the I2C bus + bring-up into the sampler task (core 1, `sampler_task_start(sensors_boot)`) did NOT fix it; `CONFIG_I2C_ISR_IRAM_SAFE=y` (sdkconfig.defaults) did → shared flash cache was the cause.
- 60 s run (62 lines): samples 1001-1002, lost/i2c_err/no_int 0, dt 994-1001, read_max 343-409, lat_avg 12, read_avg ~300, dt_avg 998.64 µs (MPU clock +0.14 %, learner computed 1001.4 Hz), heap 383812 flat, sampler stack_free 1828/4096. TASKS.md "samples=1000±1" should become "10^6/dt_avg ± 1": ask the user at wrap-up.
- Decision (user, 2026-11-28): `lost` = gaps in ISR timestamps, `lost += round(dt/1000) - 1`; ISR pending count kept as `ovr`. ADR-001 amendment written. Exp (a) rerun: samples 461 lost 539 (ovr 41).
- Exp (b) SDA→GND ≈3.3 s: i2c_err 7-9/s (32 total, latched INT → only recovery reads touch the bus), no_int 7-9/s, ~3 bus resets, back to 1002 in the first full second. Open: samples missed during an outage show as no_int, not lost (dt chain restarts after a timeout).
- Exp (c) INT pulled ≈3 s: no_int 10/s, samples 0, recovers (learner predicted all three). Contact bounce on pull/reinsert: dt_min 78/206/394 µs, ovr up to 12: fake edges, consider a dt sanity check.
- Meter GPIO10 normal run: 0.51 V → t_high 159 µs (V_high 3.2); lat_avg 12 µs, so INT clears ≈147 µs into the read; estimate (overhead before the transfer + 3 bytes) 177 µs → −10 %, within ±30 %. Learner predicted 0.15 V (counted only the ISR latency). Analyzer (INT on D2) could pin the clear point.
- TASKS.md amendments to propose: samples = 10^6/dt_avg ± 1; (a) lost via dt gaps ≈ 540/s; (b) i2c_err ≈ 10/s with latched INT; meter formula with the module's V_high and "ISR → INT clear"; CQ4 premise (vTaskDelay(2) = 1-2 ms at 1 kHz).
- Misconceptions: none wrong on predictions except the meter (0.15 V); "can't say" on exp (a).
- `W ledc: GPIO 14 is not usable` explained (gpio_config reserves the pin, ledc.c:826-828): harmless, comment in main.c.
- Known limits carried forward: outage losses show as no_int (dt chain restarts after a timeout); contact-bounce edges (dt 78 µs) are counted as samples. Optional DBG square wave not done.
- Checkpoint 2 traps: `hal_time_now_us()` not IRAM_ATTR; `gpio_intr_enable()` also fixes the ISR core (gpio.c:185-193); `gpio_set_level` in IRAM only with CONFIG_GPIO_CTRL_FUNC_IN_IRAM.

### 2026-11-28 — T06 MPU-6050 (done, 3fa24dd)
- Moved to Linux; installed ESP-IDF v6.1.1 (user: "install latest"). Recall R027 (400 kHz vs reads/s) repeated the 400000-per-second misconception, then answered 166 correctly.
- User asked "do it for me" for the driver, the 10 Hz poll and the offset correction; each explained as a lesson. Learner: reset byte 0x80 (correct), why bit 7 is compared (got it after the 0x81 nudge), int16 overflow of x - offset (correct).
- Bench (Claude captured the serial log, board placed by the user): raw flat mag 1.17 g; flip test → offset (learner chose A after a filled-in table); six-position calibration; corrected 0.998–1.013 g in all five positions; tap peak 1.474 g (1 of 86 samples > 1.3 g).
- CQ1–3 saved in docs/log.md. Misconception: gave 1 073 741 824 (32768²) as LSB/g; asked for the CQ2 answer once (declined, step shrunk).
- Committed + pushed 3fa24dd; CLAUDE.md updated for Linux/v6.1.1. Recall R028–R031 added.

### 2026-11-10 — logic-analyzer skill
- Walked through one PulseView-decoded temperature read (S W76 FA Sr R76 7E F4 00 N P -> adc_T 0x7EF40 -> 22.79 °C). Learner first said the sensor ACKs the read bytes; after the hint "the receiver ACKs" answered correctly (master ACKs 7E/F4, NACKs the last byte to stop). Candidate recall item: who ACKs in a read and why the last byte is NACKed.
- Session ended here; next session starts T06 (MPU-6050 wake, 1 kHz config, gravity check).
- Built and pushed the `logic-analyzer` skill to eoffers51/claude-skills (embedded-agents 0.3.0). Self-test on a synthetic copy of the reference read passes (S W76 FA Sr R76 7F 74 00N P, 54/54 data clocks, 400 kHz, adc_T 0x7F740). Register names come from this project's `#define`s (`la.py regmap`). Bench run pending sigrok-cli install.
- Found: 0x7F740 -> 23.44 °C with dig_T1=27984, dig_T2=26460, dig_T3=50; the 23.12 °C in the earlier note does not match, so its source needs checking before it goes into docs/log.md.

### 2026-11-10 — T05 wrap-up (task-check, CQ1–3 saved)
- Task-check on T05: every Verified-result item evidenced in `docs/log.md` and `docs/measurements.jsonl` (id 0x60, dig values, ctrl_meas 0x27 read back, ODR 166.7 Hz typ / 144.4 Hz worst, reads/s 166/167, finger +3.44 °C in 13 s and back down, 7 host tests 0 failing as logged; the examiner could not re-run them).
- Temperature judgement: the probe on the chip gave 23.0 °C against a sensor value of ≈23.2 °C (+0.2 °C, within ±1.0 °C; the sensor value was taken from the steady log, not at the same moment). In air the probe gave 21.5 °C (+1.73 °C), not like for like: the chip sits ≈1.5 °C above room air (board heat and/or self-heating), so the gap is physical, not a sensor error. Next time capture the sensor value at the same moment as the meter reading.
- CQ1–3 saved in `docs/log.md`. CQ3's first answer looked copied from a reference; the learner then gave own phrases and the draft was built from those.
- Explainers: T05 https://claude.ai/artifact/NjutphUZoRWoefLeuyzLaV ; "I2C Sensors for Newbies" ep. 1 https://claude.ai/artifact/PCTsHN4sGhLCDkMsdCQt1H
- Recall: R006 answered with a nudge 2026-11-10, stays box 2, next 2026-11-13. R023–R027 added from T05 (box 1, next 2026-11-11).
- Next: commit T05 on eoffers51 (not yet done), tick the TASKS.md row (coach), then T06.

### 2026-11-10 — T05 checkpoints 2–4 + bench (uncommitted)
- cp2: `ctrl_meas=0x27 config=0x00` read back. Learner built 0x27 by hand; computed ODR typ 5.5+0.5 ms → 166.7 Hz (worst 144.4 Hz; both go into docs/log.md). Read-back mismatch has its own code BMP280_ERR_READBACK (= ESP_ERR_NOT_FINISHED).
- cp3: bmp280_calc + host_test/ (7 tests pass: datasheet 2508, own calib vs double at 500k/520k/540k/484319, rounding 520008 → 2280, monotonic 400k–600k). Learner: "shifts throw away remainder bits" (correct).
- cp4: 6 ms task with xTaskDelayUntil (pdFALSE → resync, skip not burst); 0x80000 = 24.15 °C on this chip, so NO_DATA only until the first real result, cleared again on any bus error. Periodic T04 rescan removed.
- Bench: reads/s 166/167, no_data 0, err 0; 23.2 °C; finger +3.44 °C in 13 s, falls back; heap 389896 flat (task 3448 B); stack_free_min 1464 of 3072 B. Meter (read by eye): 21.5 °C in air (+1.73, not like for like), 23.0 °C on the chip vs ≈23.2 (learner did not catch the exact value, chose 23.2) → chip ≈1.5 °C above air (board heat/self-heating). Learner named ESP32 heat + self-heating as hypotheses.
- Misconceptions: reads/s computed as 400000/6 (mixed the I2C clock with the task period); prediction "is 0x75 WHO_AM_I's value" (register address vs content, corrected).
- Learner asked for a general I2C-integration page: "I2C Sensors for Newbies" ep. 1 https://claude.ai/artifact/PCTsHN4sGhLCDkMsdCQt1H
- Next: CQ1–3, then docs/log.md T05 entry (incl. both ODR values), wrap-up, commit.
- After T05 (user decision): build a `logic-analyzer` skill for the embedded-agents plugin (the local claude-skills project next to equipment-monitor, push to eoffers51/claude-skills): sigrok-cli capture (fx2lafw "Saleae Logic" clone, D0=SCL, D1=SDA), I2C decode, transaction table checked against the project drivers, .sr file for PulseView. sigrok-cli is NOT installed yet (only PulseView); PulseView must be closed while capturing. Learner capture already decoded one temp read: FA → 7F 74 00 = 0x7F740 → 23.12 °C, ≈145 µs, ≈400 kHz.

### 2026-11-10 — T05 checkpoint 1 (uncommitted)
- Recall R006 needed a nudge (first answer "measure the regulator drop"); stays in box 2.
- Prediction 20-bit max 1 048 575, room raw ≈ middle: correct. Little-endian 0x70/0x6B → 0x6B70 = 27504: correct.
- Bench: `id=0x60`; **this chip's calibration (use in host tests): dig_T1=27984 dig_T2=26460 dig_T3=50**; dig_P1=36540 P2=-10596 P3=3024 P4=5539 P5=51 P6=-7 P7=11700 P8=-11800 P9=5000. Reset wait ≈ 3 ms in the log. Heap 393344 unchanged.
- ADR-006 amended (user decision): drivers may include `hal_time.h` (`hal_time_delay_ms`) besides `hal_i2c.h`; CLAUDE.md updated to match.
- Explainer: https://claude.ai/artifact/NjutphUZoRWoefLeuyzLaV
- ODR (learner computed typ: 5.5 ms + 0.5 ms → 166.7 Hz). Decision: write both into docs/log.md at wrap-up: typ 166.7 Hz meets ≥ 150 Hz; worst case (t_max 6.425 ms) 144.4 Hz, still ≈ 3× the §1 50 Hz.

### 2026-11-10 — T04 checkpoint 3 and wrap-up (uncommitted)
- Checkpoint 3 bench: who_am_i 0x68 (MPU-6050), id 0x60 (BME280), errors 0 after the ID reads. Meter idle SDA 3.277 V, SCL 3.276 V (both in the 3.1–3.3 V window).
- Task-check on T04: all steps and verified items evidenced; CQ1–3 saved in docs/log.md. Optional 400 kHz/100 kHz scope check not done (not required). The TASKS.md row tick and the commit are still to do.
- Misconceptions: CQ2 "a parallel pull-up slows the edge" (a parallel pull-up lowers R, so it is faster); "no pull-up → lots of charging current" (the line floats, same as R003). CQ3: counted 7 bytes instead of 9 for the 6-byte read, and mixed ms with µs.
- Explainer: https://claude.ai/artifact/YS9DuhmtG34CQ1BaqbbJhp
- Still open: ask the user whether to add a correction note to the T01 rise-time answer in docs/log.md (it uses 2.2·R·C; the spec's 0.847·R·C applies).

### 2026-11-09/10 — T04 checkpoints 1–2 (uncommitted)
- Recall: R003 corrected ("no pull-up → rises too fast" → it floats); R007 key fixed: the I2C spec measures t_r 30→70 % (0.847·R·C ≈ 154 ns, inside 300 ns). The coach first graded with 2.2·R·C, which was wrong; the learner's first answer "inside" was right. T01 answer in docs/log.md still uses 2.2·R·C: ask before adding a correction note.
- Prediction 112 probes / 2 ACK correct. Bench: found 0x68 + 0x76 (BMP280 SDO low), scan ≈ 19 ms (≈ 0.17 ms/probe), heap flat.
- v6.0.2 fact: `i2c_master_probe` always runs at 100 kHz (i2c_master.c:1385); 400 kHz only on device-handle transfers. TASKS.md optional scope check (400 kHz during scan) needs rewording: ask the user.
- User's error-counter rule: NACK at a registered address or any non-OK/NOT_FOUND result counts; NACK at an empty address does not. Step 4 bench: errors 0→1→2→3 during 3 unplugged scans, stays 3 after replug, no reboot; prediction fully correct.
- Probe timeout 50 ms (> 20 ms hardware SCL timeout); neither driver path resets the controller after a probe timeout in v6.0.2. Open for checkpoint 3: read/write regs + bus reset, an invalid device index (index 0 = MPU), meter idle levels.

### 2026-11-06 — T03 Four LEDs (checkpoints 1–5)
- Prediction: 1.65 V at duty 128 correct; blue sweep changes most at low duty, correct (camera ~60 % of change in the first 0.5 s).
- Meter on GPIO14 read 4 % low with the blue LED connected (3.148 V at 255); diagnosed as ~29 Ω pin output resistance at 3.6 mA (unloaded 3.254 V). T03 target for 255 amended to "LED disconnected" (user approved).
- Green 1.000 s period, 506 ms on-time over 15 cycles; three resets dark (by eye, camera retake skipped).
- Explainer: https://claude.ai/artifact/1CR5Pk7Qye5hUHnMxGTr9J

### 2026-11-06 — T02 checkpoints 1–4
- Prediction: learner thought `pdMS_TO_TICKS(5)` at 100 Hz waits 5 ms and mixed tick rate with CPU clock; worked through integer division to 0 → `vTaskDelay(0)` only yields. Misconception to revisit: tick rate vs CPU clock (CPU is 160 MHz here, not 240).
- Prediction: learner expected `EXT (2)` for the RST button/auto-reset; board showed POWERON (EN resets the whole chip; `ESP_RST_EXT` not applicable, esp_system.h:27).
- Recall R006 answered correctly (SDA–SCL, 2×2.2 k, LDO blocks the path); moved to box 2, next 2026-11-09. R007 not asked yet. R011–R014 added from T02 (box 1, next 2026-11-07).
- CQ1–3 answered and saved in docs/log.md (2026-11-06). TASKS.md T02 row not ticked by the examiner (no write permission there); the commit on eoffers51 is not yet made.
- Learner asked "create it for me" for each checkpoint; firmware-engineer + code-reviewer used for board_hal. Reviewer finding: with MINIMAL_BUILD an unrequired component is not compiled (proved with run 1 vs run 2). `main` no longer exports INCLUDE_DIRS.
- Explainer: https://claude.ai/artifact/Hd4JvmVxAUBga2NqidRSpn
- CQ1–3 answered and saved in docs/log.md. Task-check run: steps 1–4 evidenced; step 5 (commit on eoffers51) open. R011–R014 added, R006 advanced to box 2.

### 2026-11-04 — T01 control questions and wrap-up
- Task-check run on T01. All bench values present except the pull-up and button-ohm evidence gaps listed in Current state. Learner answered CQ1–CQ3 in chat (not in `docs/log.md`, which is still to be written by the learner).
- Recall bank: R006–R010 added from T01 (LDO/ohmmeter trick, rise time vs 300 ns, InGaN current, button pairs, parked 5V question). `TASKS.md` T01 tick is pending the coach.

### 2026-11-03 — T01 checkpoints 1–4
- Pull-ups, rails, idle SDA, resistors and all eight LED voltages measured (values in Current state and `docs/measurements.jsonl`). Green LED turned out InGaN-type (V_f 2.655 V): 6.2 mA with 100 Ω; user computed 56 Ω for 12 mA and chose to keep 100 Ω. T01 verified range for green widened to 2.5–7 mA in `TASKS.md`.
- Meter workflow reworked after the user lost track of which point was captured: console hook now says "METER read … Not stored yet", and every reading ends in a Save / Repeat / Cancel dialog; three mis-placed readings were discarded.
- Explainer: https://claude.ai/artifact/LhL8X6itq5jEdf9TG5C3Ca

### 2026-11-03 — project planned
- `project-architect` read `TASK.md`, the project and academy `CLAUDE.md`, the board skill, the dental task list (format), the Lesson 1.3 host-test pattern, and verified the v6.0.2 APIs (`i2c_master`, `gptimer`, `ledc`, `esp_task_wdt` + ISR hook, `esp_sleep_enable_ext1_wakeup_io`, `esp_sleep_get_wakeup_causes`, `RTC_NOINIT_ATTR`, `esp_reset_reason`).
- Wrote `TASKS.md` (18 tasks, 5 stretch), `docs/pins.md`, `docs/bom.md`, six ADRs, this file.
- User answered the same day: BMP280 is the **4-pin** module (run from 3V3); the meter **has a temperature mode**, but the meter MCP server does not decode it (its `quantity` field knows only voltage/resistance/capacitance/diode/continuity), so before T05 either extend the server or let the user read the display; **100 Ω on every LED**. `docs/pins.md`, `docs/bom.md` and T01/T05 in `TASKS.md` were updated to match (red/yellow/green ≈ 12–14 mA, blue ≈ 4 mA).
- Next: **T01 bench check without the MCU** (meter only), then T02 skeleton.
