#pragma once

/* Application constants. Spec section numbers refer to TASK.md. */

/* §1: accelerometer sample rate in active mode. */
#define APP_SAMPLE_RATE_HZ 1000U
/* Nominal sample period in µs, for counting lost samples from timestamp gaps (sampler_task.c). */
#define APP_SAMPLE_PERIOD_US ((int64_t)(1000000U / APP_SAMPLE_RATE_HZ))

/* §2 / constraint 4: length of one analysis window. */
#define APP_WINDOW_MS 50U

/* Samples in one window: 1000 * 50 / 1000 = 50. */
#define APP_SAMPLES_PER_WINDOW ((APP_SAMPLE_RATE_HZ * APP_WINDOW_MS) / 1000U)

/* Integer division would silently drop a remainder (like pdMS_TO_TICKS(5) at 100 Hz),
 * so refuse to compile if the window is not a whole number of samples. */
_Static_assert((APP_SAMPLE_RATE_HZ * APP_WINDOW_MS) % 1000U == 0U, "window must hold a whole number of samples");

/* §8: standby sample rate. */
#define APP_STANDBY_RATE_HZ 10U

/* How often app_main logs uptime and free heap (§9: the heap must stay flat). */
#define APP_STATUS_LOG_PERIOD_MS 10000U

/* §5 / T03: blue load LED PWM. 5 kHz is far above what the eye (or the camera) sees as flicker. */
#define APP_LEDC_FREQ_HZ 5000U
/* 8 bits: duty 0..256, where 256 = always on. */
#define APP_LEDC_RES_BITS 8U

/* §1 / T04: one I2C bus for both sensors at 400 kHz (fast mode). */
#define APP_I2C_SCL_HZ 400000U

/* T04: 7-bit addresses of the two sensors, registered with the HAL at boot.
 * MPU-6050 (GY-521): 0x68 with its AD0 pin low.
 * BMP280: 0x76 with SDO low, confirmed on the bench 2026-11-09 (0x77 if SDO were high). */
#define APP_I2C_ADDR_MPU6050 0x68U
#define APP_I2C_ADDR_BMP280 0x76U

/* T04: address range of the bus scan. 0x00..0x07 and 0x78..0x7F are reserved by the I2C
 * specification for special purposes, so no ordinary device sits there. */
#define APP_I2C_SCAN_FIRST_ADDR 0x08U
#define APP_I2C_SCAN_LAST_ADDR 0x77U
_Static_assert(APP_I2C_SCAN_FIRST_ADDR <= APP_I2C_SCAN_LAST_ADDR && APP_I2C_SCAN_LAST_ADDR <= 0x7FU,
               "scan range must be a valid 7-bit address range");

/* T06: zero-g offsets of THIS GY-521's accelerometer, in raw counts at +-2 g, subtracted before
 * the magnitude (sampler_task.c, once-a-second sanity line). Measured 2026-11-28 with a two-point test per axis (board
 * flat / chip down, and the four edges): offset = (reading with the axis up + reading with the axis down) / 2. x:
 * (16956 + -15750) / 2 = +603   (+0.037 g) y: (16278 + -16437) / 2 =  -80   (-0.005 g, rounded from -79.5) z: (19200 +
 * -14118) / 2 = +2541  (+0.155 g; datasheet typical is +-80 mg, so this chip is off) Sensitivity from the same
 * readings, (up - down) / 2: 16353 / 16358 / 16659 counts/g, all within 2 % of 16384, so only the offsets are
 * corrected. A different module needs its own numbers. */
#define APP_MPU_OFFSET_X 603
#define APP_MPU_OFFSET_Y (-80)
#define APP_MPU_OFFSET_Z 2541

/* T07 sampler task (main/sampler_task.c, ADR-001).
 * Core 1: logging, app_main and (later) the control task stay on core 0, so they cannot delay the
 *   data-ready ISR or the read. The ISR follows the task's core (installed from the task).
 * Priority 10: above everything of ours (control task 5, app_main 1) and below the IDF's own system
 *   tasks that must not be starved (esp_timer 22, ipc 24).
 * Timeout 100 ms: 100 missing samples in a row means INT is dead (wire, sensor), counted as no_int.
 * Stats once per second (T07 step 4). */
#define APP_SAMPLER_CORE 1
/* T14: the task name is also the watchdog culprit name (main.c maps it to a RESET aux bit). */
#define APP_SAMPLER_TASK_NAME "sampler"
#define APP_SAMPLER_PRIO 10U
#define APP_SAMPLER_STACK_BYTES 4096U /* boot logging runs in this task too; checked via stack_free */
#define APP_SAMPLER_INT_TIMEOUT_MS 100U
#define APP_SAMPLER_STATS_PERIOD_MS 1000U
/* BMP280 raw temperature on every 6th good sample: 1000 / 6 = 166.7 Hz, the T05 rate (§1 >= 50 Hz). */
#define APP_SAMPLER_TEMP_EVERY 6U
/* MPU read failures in a row before hal_i2c_bus_reset() (T07 step 3). */
#define APP_SAMPLER_ERR_STREAK_RESET 10U
/* T13: an I2C fault goes into the black box at the first error and then every 10th (1, 10, 20, ...):
 * a 3 s outage at ~10 errors/s gives ~4 records instead of 30. */
#define APP_BB_I2C_FAULT_STEP 10U
/* T13: the dump prints at most 2 lines per control-loop pass. One line is ~5.5-6 ms on the 115200 baud
 * UART console (measured: 16 lines in 87.6 ms; 8 lines per pass = up to 49 ms). 2 lines = ~12 ms, so a
 * press during a dump still meets §9: 7 ms debounce + 12 ms < 20 ms (user's decision 2026-11-29).
 * A full 64-entry dump then takes 32 passes, ~0.7 s. */
#define APP_BB_DUMP_LINES_PER_PASS 2U
/* T14: aux of the boot RESET record = which tasks the task watchdog named (bits, so two hung tasks
 * fit in one record). 0 = no culprit (any reset that was not a task-watchdog timeout). */
#define APP_CULPRIT_BIT_SAMPLER 0x0001U
#define APP_CULPRIT_BIT_CONTROL 0x0002U
#define APP_CULPRIT_BIT_OTHER 0x8000U /* a name we do not know, e.g. a future task */

/* Control task (T08; T12 makes it the real one). Core 0 with logging and app_main, away from the
 * sampler. Priority 5: above app_main (1), below the sampler (10, other core anyway).
 * Queue: 8 events = 400 ms of windows if the control task stalls, before any is dropped (counted).
 * Loop timeout 10 ms (T12: LED patterns, §9 20 ms budget). Log once per 20 windows = 1 s. */
#define APP_CONTROL_CORE 0
#define APP_CONTROL_TASK_NAME "control"
#define APP_CONTROL_PRIO 5U
#define APP_CONTROL_STACK_BYTES 3072U /* checked via stack_free in the log line */
#define APP_CONTROL_QUEUE_LEN 8U
#define APP_CONTROL_LOOP_MS 10U
#define APP_CONTROL_LOG_EVERY_WINDOWS 20U

/* §5 blue "load" LED (T08 step 4, noise floor: user's decision 2026-11-29):
 * duty = max(0, rms_mg - 10) × 255 / (400 - 10), at most 255. 400 mg is full brightness;
 * 255 (not 256) is the top, so the LED still runs PWM at full scale (256 would be "always on").
 * Noise floor 10 mg: the sensor's own noise at rest is 4-7 mg (T08 bench), and duty 3 from that
 * noise was faintly visible through the 100 ohm resistor. Below the floor the LED is dark. */
#define APP_BLUE_NOISE_FLOOR_MG 10U
#define APP_BLUE_FULL_SCALE_MG 400U
#define APP_BLUE_DUTY_MAX 255U

/* §2 thresholds (T09 checkpoint 1). A level rises after > APP_QUALIFY_MS continuously >= on and
 * falls after > APP_QUALIFY_MS continuously < off (threshold.h). Order: warn_off < warn_on <= alarm_off < alarm_on.
 * Vibration in mg: at rest 5-6, single taps 76-110 (one window), shaking 500-970 (T08 bench). */
#define APP_QUALIFY_MS 200U
#define APP_VIB_WARN_ON_MG 150
#define APP_VIB_WARN_OFF_MG 120
#define APP_VIB_ALARM_ON_MG 300
#define APP_VIB_ALARM_OFF_MG 250
/* Temperature in 0.01 degC, RELATIVE to the ambient: warn +3 / +2, alarm +6 / +5 degC (TASKS.md T09).
 * T18 (user's request): the ambient is measured after power-on, as the mean of the first
 * APP_TEMP_AMBIENT_LEARN_WINDOWS windows with a temperature (20 x 50 ms = 1 s), and kept in RTC RAM
 * across resets, crashes and deep sleep, so a reboot while the machine is hot does not raise it.
 * After that it may only go DOWN (a colder NORMAL reading lowers it), never up.
 * Outside MIN..MAX (sensor fault, or switched on next to a hot machine) the fixed default is used. */
#define APP_TEMP_AMBIENT_DEFAULT_CENTI 2130 /* 21.3 degC, the T09 bench room (2026-11-29) */
#define APP_TEMP_AMBIENT_MIN_CENTI 500
#define APP_TEMP_AMBIENT_MAX_CENTI 3500
#define APP_TEMP_AMBIENT_LEARN_WINDOWS 20U
#define APP_TEMP_AMBIENT_STEP_CENTI 10 /* the ambient follows a colder sensor down in 0.1 degC steps, never up */
#define APP_TEMP_WARN_ON_DELTA 300
#define APP_TEMP_WARN_OFF_DELTA 200
#define APP_TEMP_ALARM_ON_DELTA 600
#define APP_TEMP_ALARM_OFF_DELTA 500

/* Buttons (T10, ADR-005 + amendment): 1 kHz tick, 8 identical samples to debounce, double-press
 * window, long press, chord hang / crash. */
#define APP_TICK_PERIOD_US 1000U
#define APP_BTN_DEBOUNCE_SAMPLES 8U
#define APP_BTN_DOUBLE_MS 300U
#define APP_BTN_LONG_MS 2000U
#define APP_BTN_HANG_MS 3000U
#define APP_BTN_CRASH_MS 6000U

/* Standby (T15, ADR-004): the control task samples every 100 ms (10 Hz) and light-sleeps in between.
 * Analysis window 100 ms = 1 sample (learner's decision 2026-11-30, TASKS.md T15 amended): the threshold
 * counts a window as its whole length, so a 500 ms window made one tap count as 500 ms > 200 ms and
 * left standby. With 1-sample windows a tap is at most 100 ms (ignored) and a real exceedance needs
 * 3 samples in a row (300 ms > 200 ms), the same §2 rule as in active mode. The MPU wakes itself at 20 Hz (cycle mode;
 * there is no 10 Hz). Handoff: how long the control task waits for the sampler to park / resume (it parks within one
 * sample normally, within APP_SAMPLER_PARK_WAIT_MS if INT is dead). Parked, the sampler wakes every
 * 100 ms to feed the watchdog (learner's decision 2). */
#define APP_STANDBY_PERIOD_US 100000
#define APP_STANDBY_RATE_HZ 10U
#define APP_STANDBY_WINDOW_MS 100U
#define APP_STANDBY_LOG_PERIOD_US 1000000
#define APP_SAMPLER_HANDOFF_TIMEOUT_MS 300U
#define APP_SAMPLER_PARK_WAIT_MS 100U

/* Deep sleep (T16, ADR-004, §8): after 60 s with no event in STANDBY. After a deep-sleep wake the
 * control task waits up to APP_SAMPLER_READY_TIMEOUT_MS for the sensor bring-up (MPU reset alone is
 * 100 ms) before it sends WAKE, because WAKE enters STANDBY, which parks the sampler. */
#define APP_IDLE_TIMEOUT_MS 60000U
#define APP_SAMPLER_READY_TIMEOUT_MS 1000U
#define APP_SAMPLER_READY_POLL_MS 10U

/* Period of the app_main loop. Timing inside the loop comes from the µs clock, not from
 * counting loops, so this only sets how quickly a change is noticed (at most this late). */
#define APP_MAIN_LOOP_MS 10U
