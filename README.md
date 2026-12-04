# Equipment Health Monitor (ESP32-S3)

This firmware watches a machine's **vibration** (MPU-6050, 1 kHz) and **temperature** (BMP280-class sensor; the module on the bench is a BME280). It has two buttons, four LEDs, a black box that survives crashes, watchdog self-monitoring and deep sleep.
It is written in plain C on **ESP-IDF v6.1.1** for the ESP32-S3-DevKitC-1 (YD-ESP32-S3 clone).

**For the reviewer (about 15 min):** the **Spec answers** section below takes each section of [TASK.md](TASK.md) and gives the requirement, how it is built (file and function), and the bench proof. The full measured table, with the log line for each value, is in [docs/verification.md](docs/verification.md). Each task's numbers are in [docs/log.md](docs/log.md).

| | |
|---|---|
| Build | `idf.py build`: **0 warnings** (checked on a fresh clone) |
| Host tests | **139 tests, 0 failures**: 6 hardware-free components, Unity + gcc `-Wall -Wextra -Werror -std=c11` |
| Lint | clang-tidy: **0 findings in project code** |
| Spec check | 12 of 12 rows in `docs/verification.md` pass (10-min soak, 2026-12-04) |

## Architecture

```mermaid
flowchart TB
    subgraph APP["main/ : tasks and glue"]
        SAMP["sampler_task<br/>core 1, prio 10<br/>1 kHz reads"]
        CTRL["control_task<br/>core 0, 10 ms loop"]
        BTN["buttons<br/>1 kHz timer ISR"]
        MAIN["main.c<br/>boot, black box"]
    end
    subgraph LOGIC["logic: pure C11, host-tested"]
        AN["analysis + threshold"]
        BD["button_decoder"]
        FSM["monitor_fsm"]
        IND["indicator"]
        BB["blackbox"]
        BC["bmp280_calc"]
    end
    DRV["drivers: mpu6050, bmp280"]
    HAL["board_hal: the only code with driver/* and esp_* system calls"]
    SAMP --> AN & BC & DRV
    SAMP -- "50 ms window results (queue)" --> CTRL
    BTN --> BD
    BTN -- "button events (queue)" --> CTRL
    CTRL --> FSM & IND & BB
    MAIN --> BB
    DRV --> HAL
    APP --> HAL
```

- **Sampler (core 1):** wakes on every MPU data-ready interrupt, reads the sample, and sends one result per 50 ms window to the control task.
- **Control task (core 0):** runs every 10 ms. It applies thresholds, runs the FSM, and drives the LEDs, black box, standby and sleep.
- **Logic components:** take plain values and return results. They have no ESP-IDF headers, so they compile and are tested on a PC. The build enforces this: a logic component lists no ESP-IDF component in its `REQUIRES` (`indicator` requires only `monitor_fsm`, another logic component).
- **Decisions:** [docs/adr/](docs/adr/) (ADR-001…006, each with amendments from the bench). Device states: [docs/fsm.md](docs/fsm.md).

## State machine

The diagram shows only state changes. Every cell, including the ignored ones, is in [docs/fsm.md](docs/fsm.md). `lvl` is the level from the thresholds: N, W or A.

```mermaid
stateDiagram-v2
    [*] --> SLEEP : power on
    SLEEP --> NORMAL : BOOT
    SLEEP --> STANDBY : WAKE (button)

    NORMAL --> WARNING : lvl W
    NORMAL --> ALARM : lvl A
    NORMAL --> STANDBY : MODE short
    NORMAL --> SLEEP : MODE hold > 2 s

    WARNING --> NORMAL : lvl N
    WARNING --> ALARM : lvl A
    WARNING --> SLEEP : MODE hold > 2 s

    ALARM --> ALARM_ACK : ACK
    ALARM --> WARNING : lvl W
    ALARM --> NORMAL : lvl N

    ALARM_ACK --> NORMAL : lvl N
    ALARM_ACK --> ALARM : lvl A

    STANDBY --> NORMAL : MODE short
    STANDBY --> WARNING : lvl W (back to 1 kHz)
    STANDBY --> ALARM : lvl A (back to 1 kHz)
    STANDBY --> SLEEP : MODE hold or 60 s idle
```

| State | Sampling | Green | Yellow | Red | Blue |
|---|---|---|---|---|---|
| NORMAL | 1 kHz | 500/500 ms | off | off | load |
| WARNING | 1 kHz | 500/500 ms | **on** | off | load |
| ALARM | 1 kHz, never sleeps | 500/500 ms | off | **100/100 ms blink** | load |
| ALARM_ACK | 1 kHz | 500/500 ms | off | **solid** | load |
| STANDBY | 10 Hz + light sleep | 100 ms flash every 2 s | off | off | off |
| SLEEP | deep sleep, sensors asleep | off | off | off | off |

Overlays on top of the states: after a fault reboot, red flashes the reset-cause code. While both buttons are held, yellow (3 s) and then red (6 s) show what releasing them will do.

Rules worth knowing:
- MODE short works only in NORMAL and STANDBY. An operator can't send an alarm to standby.
- The alarm is not latched: an unacknowledged ALARM follows the level down.
- ACK in NORMAL is ignored, but it is still written to the black box.

## Spec answers (§1–§9)

### §1 Measurement

| Requirement | How it is built | Proof |
|---|---|---|
| Vibration at 1000 Hz from data-ready or FIFO | The MPU INT pin (latched, push-pull) triggers an IRAM edge ISR. The ISR timestamps the edge and notifies the sampler task, which does one 6-byte read per sample. There is no polling. (`hal_gpio` edge ISR, `main/sampler_task.c`, ADR-001) | 1001–1002 samples/s; interval **991–1003 µs** over 10 min |
| Temperature at the highest rate, ≥ 50 Hz | BMP280 in normal mode (oversampling ×1, 0.5 ms standby). It is read after every 6th MPU sample, inside the same 1 ms slot. | **166.7 Hz** (`temp_reads=167`/s) |
| Both sensors on one I2C bus at 400 kHz | One bus, owned by the sampler (in standby, by the control task: one owner at a time, handed over with an ack) | SCL 400.0 kHz on the logic analyzer (T04) |
| No sample lost; losses counted (FIFO overflow, I2C errors) | `lost` comes from gaps in the ISR timestamps (`round(dt/1000) − 1`). `i2c_err`, `no_int` (timeout + recovery read) and `ovr` are counted too. The once-per-second log goes through a 1-slot queue, so the sampler never blocks on printing. | 10-min soak: `lost=0 i2c_err=0 no_int=0` |

### §2 Analysis

| Requirement | How it is built | Proof |
|---|---|---|
| RMS of dynamic acceleration (gravity removed) | `analysis`: a per-axis EMA (α = 1/256) tracks gravity. The magnitude of (sample − gravity) gives the RMS over 50-sample windows, in mg. | at rest 5–6 mg, shaking 539–973 mg; host test with a 50 Hz sine: −0.2 % |
| Temperature mean | `analysis`: mean of the readings in the same window | at rest 21.28–21.30 °C |
| Warning and alarm thresholds | `threshold`: vibration 150 / 300 mg; temperature **ambient + 3 / + 6 °C**. The ambient is measured in the first second after power-on, kept in RTC RAM across resets and sleep, and only ever lowered, never below 5 °C (so a warm start corrects itself, a hot machine never raises it, and one wrong reading cannot pull it down for good). `analysis/ambient.c`, 10 host tests | `ambient=22.95 C (measured)` → `22.65 (lowered)` → after deep sleep `22.65 (kept from power-on)` |
| Spike ≤ 20 ms ignored, > 200 ms triggers | The level changes only when its timer passes `APP_QUALIFY_MS` = 200 ms (the 5th 50 ms window). | host test: 20 ms spike at 3000 mg → no change, 250 ms → ALARM at 201 ms; bench 200 ms |
| No flicker (hysteresis) | Separate on/off levels: vibration 150/120 and 300/250 mg; temperature +3/+2 and +6/+5 °C | finger test: WARNING on at 24.54 °C, off only at 23.29 °C |

### §3 Device states

| Requirement | How it is built | Proof |
|---|---|---|
| Normal, Warning, Alarm, Alarm Acknowledged, Standby, Sleep | `monitor_fsm`: one table of `{next state, actions}` cells, specified in [docs/fsm.md](docs/fsm.md). `control_task.c: apply()` is the only place where actions take effect. | 41 FSM host tests; 98 state changes on the bench, all as in fsm.md |
| Acknowledged alarm → Normal when the signals are normal; a new exceedance → Alarm | ALARM_ACK leaves on the level going back to NORMAL; a new ALARM level gives ALARM again | bench: `ALARM->ALARM_ACK ev=ACK_PRESS` (T17) |

### §4 Buttons

| Requirement | How it is built | Proof |
|---|---|---|
| ACK = acknowledge; MODE short = active/standby; hold > 2 s = sleep; double = dump | `button_decoder`, fed from a 1 kHz gptimer ISR (`main/buttons.c`, all in IRAM): 8-sample debounce, double press within 300 ms, long press 2000 ms. Events go through a FIFO and a queue to the control task. | 26 decoder host tests; ISR 3.2 µs idle |
| Each press triggers exactly once | One event per edge, decided in the decoder state machine; a chord is classified on release (ADR-005). A button held at wake-up is marked "already held", so the wake press is not used again. | bench: every press logged once; `isr_drops=0 fifo_ovf=0` |

### §5 Indication

| Requirement | How it is built | Proof |
|---|---|---|
| Green = alive, steady slow blink | `indicator`: 500 ms on / 500 ms off when active; a 100 ms flash every 2 s in standby | 10 indicator host tests (every pattern by time); demo video |
| Yellow = warning; red fast blink in alarm, solid when acknowledged | `indicator`: red 100 ms on / 100 ms off in ALARM, solid in ALARM_ACK | same host tests; demo video (finger test, shake, ACK) |
| Blue brightness ∝ vibration | LEDC 5 kHz, 8 bit; duty = RMS above a 10 mg noise floor, full at 400 mg | rest duty 0, shaking 255 |
| After a fault reboot, red flashes the reset-cause code | `hal_sys_reset_was_fault()` → `indicator_start_reset_code(esp_reset_reason)`: flashes 200 ms on / 300 ms off, then a 1 s pause | crash → 4 flashes (PANIC), hang → 6 flashes (TASK_WDT); no flashes after a power-on or software reset |

### §6 Black box

| Requirement | How it is built | Proof |
|---|---|---|
| The last 64 timestamped events (state changes, buttons, exceedances, faults incl. I2C, sleep/wake, reboots) | `blackbox`: a ring of 64 × 8-byte records (t_ms, type, arg, aux) in a 532-byte store. The control task is the only writer. Faults: I2C read errors (the 1st and every 10th), and a sensor that does not come up at boot (`mpu6050 not started` / `bmp280 not started`). | 14 host tests (ring wrap, 64-entry limit) |
| Survives reboot, crash and sleep; clean after power loss | The store sits in **RTC no-init RAM** (`hal_rtcmem`, ADR-002) with a magic word and **CRC-16** (written by hand, no `esp_rom_crc`). At boot, `blackbox_open()` keeps the log if it is valid and wipes it if not. | SW reset → `RESTORED count=15 boot=2`; USB unplugged 10 s → `FRESH (magic)`, only the reset entry |
| Corrupted log detected, not shown | magic → CRC → index check | one flipped byte → `FRESH (crc)` |
| First entry after every start = reset reason | `main.c` adds `RESET <reason>` before any task starts, plus the watchdog culprit when there is one | every dump starts with `RESET n` |
| Dump to the console | MODE double press. It prints from a copy, 2 lines per 10 ms pass, so buttons stay fast during a dump. | press during a dump: about 15 ms |

### §7 Self-monitoring

| Requirement | How it is built | Proof |
|---|---|---|
| A hang is noticed within 1 s, the culprit logged, the device reboots | **Task watchdog**, 1 s, with panic (`sdkconfig.defaults`). The sampler feeds it **only after a real data-ready sample**; the control task feeds it once per loop. The ISR hook `esp_task_wdt_isr_user_handler()` saves the culprit's name to RTC RAM, and the next boot logs it. (ADR-003) | hang: 997 / 995 ms → `RESET 6 (TASK_WDT) culprit=control` |
| Includes a stalled sensor read | Recovery reads after a timeout do **not** feed the watchdog, so a dead sensor is reported. | INT wire pulled → culprit `sampler` after ≈ 0.95 s |
| Both buttons 3 s = hang, 6 s = crash | The decoder classifies the chord on release → `simulate_hang()` (endless loop) / `simulate_crash()` (`abort()`) | crash → `RESET 4 (PANIC)`, 4 red flashes |

### §8 Power saving

| Requirement | How it is built | Proof |
|---|---|---|
| Standby: 10 Hz, CPU sleeps between samples, sensors in low-power modes | MODE parks the sampler. The control task then puts the MPU in **cycle mode** (20 Hz wake) and the BMP280 in **forced mode**, and does one sample per 100 ms with **light sleep** until the next deadline (`hal_sleep_light_until`, ADR-004). | 10 cycles/s, `sleep: TIMER=10`/s |
| Never sleep during an alarm | A warning in STANDBY already switches back to active, so ALARM can't start in standby. | 0 standby/sleep lines from WARNING through ALARM and ALARM_ACK |
| 60 s idle in standby → deep sleep, sensors asleep, any button wakes, sleep-cycle count kept | `standby_idle_check()` (any button event restarts the timer). `enter_deep_sleep()`: MPU sleep, BMP280 sleep, LEDs off, wait for release, EXT1 wake on GPIO4 or GPIO5, count kept in the black-box header | idle 60.00 s ×3; cycles 1/2/3; GPIO4/5 3.2 V and LEDs 0 V in deep sleep |
| Back to active without glitches | The MPU clock (PLL) settles 30 ms before data-ready is turned back on (ADR-001, T17 amendment). | interval after a resume 993–1001 µs (it was 1051 µs before the fix) |

### §9 Timing and resources

| Requirement | Limit | Measured (T17) |
|---|---|---|
| Button → LED, active | ≤ 20 ms | **≤ 8.4 ms** (94 presses; 7 ms of it is the debounce) |
| Button → LED, standby | ≤ 50 ms | **≤ 7.7 ms** (22 presses) |
| Sample interval jitter | ±50 µs | **991–1003 µs** (timestamps taken in the ISR) |
| Free heap does not drop over 10 min | flat | **372 916 B** at 60, 600 and 660 s; tasks and queues are created once at boot, no `malloc` after that |

## Log evidence

Real serial output from the bench on 2026-12-04 (T17/T18 captures, current firmware unless noted). The `I (ms)` stamp is the FreeRTOS tick, which falls behind during light sleep. `t=` is the µs clock in ms and is the real time. The `←` notes are added here; they are not in the log.

**Boot: reset reason first, then the black box, then the sampler** (§6)
```
I (256) boot: reset_reason=1 (POWERON)
W (266) blackbox: FRESH (magic)                       ← power was off: RTC RAM is garbage, start clean
I (268) blackbox: size=532 of 600 bytes at 0x50000034
I (274) blackbox: + RESET 1 (POWERON)                 ← first entry = reset reason
I (436) sampler: core=1 prio=10, edge ISR on GPIO10
```

**1 kHz sampling, every second plus the whole-run totals** (§1, §9)
```
I (64526) sampler: samples=1002 lost=0 ovr=0 i2c_err=0 no_int=0 dt_min=994 dt_max=1000 read_max=448 lat_avg=12
I (64530) sampler: run: samples=61319 lost=0 i2c_err=0 no_int=0 temp_err=0 dt_min=993 dt_max=1001 dt_max_at_s=6 resumes=5
```
After 5 standby round trips: nothing lost, and every interval was within 993–1001 µs (limit 950–1050).

**Vibration: qualified level → alarm → ACK → back to normal** (§2, §3, §4, §9)
```
I (343064) control: level vib NORMAL->ALARM t=379863 value=771 mg          ← RMS above 300 mg for > 200 ms
I (343065) control: state NORMAL->ALARM ev=LEVEL_CHANGED(A) t=379863       ← red fast blink
I (345175) control: btn ACK_PRESS t=381973 state=ALARM->ALARM_ACK lat_us=8385 isr_us=7000   ← contact → LED 8.4 ms
I (345185) control: state ALARM->ALARM_ACK ev=ACK_PRESS t=381973           ← red solid
I (347357) control: level vib ALARM->WARNING t=384157 value=91 mg          ← below 250 mg (alarm off), hysteresis
I (347507) control: level vib WARNING->NORMAL t=384306 value=51 mg         ← below 120 mg (warning off)
I (347508) control: state ALARM_ACK->NORMAL ev=LEVEL_CHANGED(N) t=384306   ← acknowledged alarm returns to NORMAL
I (348206) control: level vib NORMAL->WARNING t=385005 value=675 mg        ← new exceedance...
I (348357) control: state WARNING->ALARM ev=LEVEL_CHANGED(A) t=385155       ← ...triggers the alarm again
```

**MODE short: active → standby, sensors to low power, light sleep 10×/s** (§8; soak firmware)
```
I (107407) mpu6050: pwr_mgmt_1=0x28 pwr_mgmt_2=0x87 int_enable=0x00        ← MPU cycle mode, gyros off
I (107408) bmp280: mode=forced ctrl_meas=0x25 err=ESP_OK                   ← BMP280 forced mode
I (107411) control: state NORMAL->STANDBY ev=MODE_SHORT t=107174
I (107494) control: standby: cycles/s=10 i2c_err=0 resync=0 awake_max_us=7892 temp=19.55 | sleep: TIMER=10 ...  ← 10 samples, 10 light sleeps per second
I (108027) control: standby: left, sampler resumed ok in 2173 us
```

**Alarm in standby: leaves standby at WARNING, then no sleep at all** (§8)
```
I (18823) control: standby: left, sampler resumed ok in 1990 us            ← finger on the BMP280: warning level
I (18824) control: state STANDBY->WARNING ev=LEVEL_CHANGED(W) t=31378      ← back to 1 kHz, light sleep stops
I (88056) control: level temp WARNING->ALARM t=100615 value=27.50 C
I (93099) control: btn ACK_PRESS t=105657 state=ALARM->ALARM_ACK lat_us=8317 isr_us=7000
```
From here to the end of the capture there is no `standby:` / `sleep:` line.

**MODE double press: black-box dump** (§4, §6; soak firmware)
```
I (174256) control: btn MODE_DOUBLE t=211055
I (174257) control: black box: 64 entries, boot=1, sleep_cycles=0, oldest first
I (174263) control: #0 boot=1 t=159413 STATE 0 4 (NORMAL)
I (174268) control: #1 boot=1 t=161838 BUTTON 2 0 (MODE_PRESS)
I (174284) control: #2 boot=1 t=162258 BUTTON 3 0 (MODE_SHORT)
I (174284) control: #3 boot=1 t=162258 STATE 4 0 (STANDBY)
```

**Temperature baseline learned at power-on, only lowered, kept across deep sleep** (§2; final firmware)
```
I (1438) control: ambient=22.95 C (measured): warning 25.95 C, alarm 28.95 C   ← first second after power-on (sensor still warm)
I (27502) control: ambient=22.65 C (lowered): warning 25.65 C, alarm 28.65 C   ← sensor cooled: baseline follows down
I (32844) control: state NORMAL->SLEEP ev=MODE_LONG t=32614
I (279) boot: reset_reason=8 (DEEPSLEEP) wake=EXT1 pins=0x10 cycles=1
I (291) control: ambient=22.65 C (kept from power-on): warning 25.65 C, alarm 28.65 C   ← not re-learned after the wake
```

**Heap is flat over 10 minutes** (§9; soak firmware)
```
I (60291) status: uptime_s=60 free_heap=372916 min_free_heap=372916
I (563265) status: uptime_s=600 free_heap=372916 min_free_heap=372916
```

**Watchdog, crash and deep sleep** (§7, §8; quoted from the T14 and T16 bench results in [docs/log.md](docs/log.md))
```
RESET 6 (TASK_WDT) culprit=control aux=0x0002    ← both buttons ~3 s: hang noticed after 997 ms, culprit named
RESET 6 (TASK_WDT) culprit=sampler aux=0x0001    ← INT wire pulled: stalled sensor read noticed after ~0.95 s
RESET 4 (PANIC)                                  ← both buttons ~6 s: abort(), then 4 red flashes
SLEEP 0 1, RESET 8, WAKE 32 1, STATE STANDBY     ← black box across a deep sleep: sleep, wake reset, WAKE (MODE pin), cycle count kept
held at boot: mode=1 (consumed)                  ← the wake press does not also toggle the mode
```

## Known limits (honest list)

- **The vibration alarm is not latched** (a learner decision in T11). It ends 50–450 ms after the shaking stops, which is hard to acknowledge by hand. The temperature alarm stays on long enough. Latching it would be one FSM cell.
- **This board loses RTC RAM on an EN reset** (RST button, flashing, sometimes opening the serial port). The black box survives software resets, crashes, watchdog resets and deep sleep, as §6 needs (ADR-002 amendment).
- The full 10-minute soak ran on the firmware *before* the last two fixes (resume clock settle, BMP280 raw `0x80000` = 24.15 °C). Both fixes were then checked in short runs.
- **A sensor stall that does not go away gives a reboot loop.** With the INT wire broken the MPU still answers at boot, so the sampler starts, gets no sample, and the watchdog resets the device about once a second, as §7 asks. Each reset adds a `RESET 6 culprit=sampler` record, so after a minute or two the black box holds only those. A limit ("after 3 watchdog resets in a row, run without vibration and show it") is not built.
- **A reset in the middle of a black-box write loses the log.** `blackbox_add()` changes the record and then recomputes the CRC over the whole store (about 0.6 ms, ADR-002). A reset between the two (a watchdog reset caused by the *other* task, a brown-out) leaves a wrong CRC, and the next boot starts `FRESH (crc)`: corruption is detected, as §6 asks, but the history is gone. Two copies written in turn would close this gap.
- **Black-box time stamps are 32-bit milliseconds since boot**: they wrap after 49.7 days of uptime without a reset. The LED patterns and timers are wrap-safe; only the printed `t=` starts again from 0.
- **A missing sensor is not shown on an LED.** It is logged and written to the black box at boot, and the device runs on with the other signal; the green LED still blinks "alive".
- **The temperature baseline never goes up** until power-off. A cold draught lowers it for good, and the room warming up by 3 °C afterwards reads as a warning.

## Hardware

| Bench | Demo video (1:38, click to play) |
|---|---|
| <img src="docs/media/bench.jpg" alt="Bench: ESP32-S3 board, GY-521, BMP280, two buttons, four LEDs on a breadboard" width="360"> | <a href="docs/media/demo.mp4"><img src="docs/media/demo-poster.jpg" alt="Demo video: LEDs reacting to shaking, the finger heat test and the buttons" width="300"></a> |

![Wiring](docs/wiring.svg)

| Signal | GPIO | Notes |
|---|---|---|
| BTN_ACK / BTN_MODE | 4 / 5 | to GND, internal pull-up; RTC pins for the deep-sleep wake |
| I2C SDA / SCL | 8 / 9 | both sensors, 400 kHz, pull-ups on the modules |
| MPU INT | 10 | data-ready, active high |
| LED green / yellow / red / blue | 11 / 12 / 13 / 14 | 100 Ω to GND; blue on LEDC PWM |

Everything is on header J1. Pin reasons: [docs/pins.md](docs/pins.md); parts: [docs/bom.md](docs/bom.md).

## Build, flash, test

```bash
source ~/.espressif/tools/activate_idf_v6.1.1.sh && export PATH=$IDF_PATH/tools:$PATH
idf.py set-target esp32s3 && idf.py build      # settings come from sdkconfig.defaults
idf.py -p /dev/ttyACM0 flash monitor           # Ctrl+] to leave
host_test/run_tests.sh --clean                 # in a shell WITHOUT the IDF environment
```

Lint (clang-tidy with `.clang-tidy`; needs its own clang build folder, the result is in `warnings.txt`):

```bash
idf.py -B build_clang -D IDF_TOOLCHAIN=clang build
idf.py -B build_clang clang-check --run-clang-tidy-options "-quiet"
```

## Repository layout

| Path | What is in it |
|---|---|
| `main/` | `main.c` (boot, wiring), `sampler_task.c`, `control_task.c`, `buttons.c`, `app_config.h` (every tunable number), `board_pins.h` |
| `components/board_hal/` | the only code that includes ESP-IDF drivers and system headers |
| `components/mpu6050/`, `bmp280/` | register-level sensor drivers on top of `hal_i2c.h` |
| `components/analysis/`, `bmp280_calc/`, `button_decoder/`, `monitor_fsm/`, `indicator/`, `blackbox/` | hardware-free logic, plain C11 |
| `host_test/` | Unity tests for the logic, built with the PC's gcc |
| `docs/` | ADRs, pin budget, FSM table, verification table, the learning log, per-task explainers |
