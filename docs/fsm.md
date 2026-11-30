# Device FSM and LED patterns (T11)

Paper design of §3 (states), §4 (button actions), §5 (indication) and §8 (which states sleep).
T12 turns the transition table into the `const` table in `components/monitor_fsm`, and the LED table into `components/indicator`.

## States

| State | Meaning |
|---|---|
| `NORMAL` | active mode (1 kHz), all signals below warning |
| `WARNING` | active mode, worst level = warning |
| `ALARM` | active mode, worst level = alarm, not yet acknowledged |
| `ALARM_ACK` | alarm acknowledged by the operator, level not yet back to normal |
| `STANDBY` | 10 Hz sampling, light sleep between samples |
| `SLEEP` | deep sleep (sensors asleep too) |

## Events

| Event | Source | Meaning |
|---|---|---|
| `LEVEL_CHANGED(lvl)` | thresholds (T09) | worst of vib/temp changed; `lvl` = NORMAL / WARNING / ALARM |
| `ACK_PRESS` | button decoder | ACK short press |
| `MODE_SHORT` | button decoder | MODE short press |
| `MODE_DOUBLE` | button decoder | MODE double press |
| `MODE_LONG` | button decoder | MODE held > 2 s |
| `CHORD_HANG` | button decoder | both buttons ≥ 3 s, released |
| `CHORD_CRASH` | button decoder | both buttons ≥ 6 s, released |
| `IDLE_TIMEOUT` | control task | 60 s without activity |
| `BOOT(reset_reason)` | app_main | start after reset / power-on |
| `WAKE(ext1_mask)` | app_main | start after a deep-sleep wake |

## Actions (fixed list)

`SET_RATE_ACTIVE`, `SET_RATE_STANDBY`, `LOG_EVENT`, `DUMP_BLACKBOX`, `ENTER_DEEP_SLEEP`, `SIMULATE_HANG`, `SIMULATE_CRASH`, `RESTART_IDLE_TIMER`

## Fixed decisions (from TASKS.md / ADRs)

- Power-on starts in `NORMAL`.
- A deep-sleep wake starts in `STANDBY`.
- `ALARM` from `STANDBY` switches to the active rate.
- `ALARM_ACK` → `NORMAL` when the level is back to NORMAL.
- A new ALARM level in `ALARM_ACK` → `ALARM`.
- `IDLE_TIMEOUT` only counts in `STANDBY`.

## Transition table

Cell format: `NEXT_STATE / ACTION, ACTION`, `stay / ACTION` (same state, actions only) or `ignored` (same state, no action). `LEVEL_CHANGED` has one result per new level: `N:` normal, `W:` warning, `A:` alarm.

### Conventions

- **Initial state.** `monitor_fsm_init()` starts in `SLEEP`, read as "not running". The first event is always `BOOT` or `WAKE`, which moves it to `NORMAL` or `STANDBY`. A deep-sleep wake is a chip reset, so the FSM in RAM restarts in `SLEEP` and the `WAKE` cell is a real transition.
- **Input logging is not an FSM action.** The control task writes every button event and every level change into the black box *before* calling the FSM (§6: button presses and threshold exceedances). So `ignored` cells still leave a trace. `LOG_EVENT` in the table means "log this state change / this action".
- **Invariant: `STANDBY` ⇒ level = NORMAL.** Standby is entered only from `NORMAL`, and any level ≠ NORMAL leaves it. So `LEVEL_CHANGED(N)` cannot reach `STANDBY`.
- **The alarm is not latched.** An unacknowledged `ALARM` follows the level down (to `WARNING` or `NORMAL`). The black box keeps the record that it happened.
- `MODE_PRESS` (the press edge) is not an FSM event: it only drives the LED press feedback in the control task (T10).

| State \ Event | LEVEL_CHANGED | ACK_PRESS | MODE_SHORT | MODE_DOUBLE | MODE_LONG | CHORD_HANG | CHORD_CRASH | IDLE_TIMEOUT | BOOT | WAKE |
|---|---|---|---|---|---|---|---|---|---|---|
| `NORMAL` | N: ignored · W: `WARNING` / LOG_EVENT · A: `ALARM` / LOG_EVENT | ignored | `STANDBY` / SET_RATE_STANDBY, RESTART_IDLE_TIMER, LOG_EVENT | stay / DUMP_BLACKBOX | `SLEEP` / LOG_EVENT, ENTER_DEEP_SLEEP | stay / LOG_EVENT, SIMULATE_HANG | stay / LOG_EVENT, SIMULATE_CRASH | ignored | ignored | ignored |
| `WARNING` | N: `NORMAL` / LOG_EVENT · W: ignored · A: `ALARM` / LOG_EVENT | ignored | ignored | stay / DUMP_BLACKBOX | `SLEEP` / LOG_EVENT, ENTER_DEEP_SLEEP | stay / LOG_EVENT, SIMULATE_HANG | stay / LOG_EVENT, SIMULATE_CRASH | ignored | ignored | ignored |
| `ALARM` | N: `NORMAL` / LOG_EVENT · W: `WARNING` / LOG_EVENT · A: ignored | `ALARM_ACK` / LOG_EVENT | ignored | stay / DUMP_BLACKBOX | ignored | stay / LOG_EVENT, SIMULATE_HANG | stay / LOG_EVENT, SIMULATE_CRASH | ignored | ignored | ignored |
| `ALARM_ACK` | N: `NORMAL` / LOG_EVENT · W: ignored · A: `ALARM` / LOG_EVENT | ignored | ignored | stay / DUMP_BLACKBOX | ignored | stay / LOG_EVENT, SIMULATE_HANG | stay / LOG_EVENT, SIMULATE_CRASH | ignored | ignored | ignored |
| `STANDBY` | N: ignored (cannot happen) · W: `WARNING` / SET_RATE_ACTIVE, LOG_EVENT · A: `ALARM` / SET_RATE_ACTIVE, LOG_EVENT | stay / RESTART_IDLE_TIMER | `NORMAL` / SET_RATE_ACTIVE, LOG_EVENT | stay / DUMP_BLACKBOX, RESTART_IDLE_TIMER | `SLEEP` / LOG_EVENT, ENTER_DEEP_SLEEP | stay / LOG_EVENT, SIMULATE_HANG | stay / LOG_EVENT, SIMULATE_CRASH | `SLEEP` / LOG_EVENT, ENTER_DEEP_SLEEP | ignored | ignored |
| `SLEEP` | ignored | ignored | ignored | ignored | ignored | ignored | ignored | ignored | `NORMAL` / SET_RATE_ACTIVE, LOG_EVENT | `STANDBY` / SET_RATE_STANDBY, RESTART_IDLE_TIMER, LOG_EVENT |

## Edge cases

- **ACK_PRESS in `NORMAL`:** ignored, there is no alarm to acknowledge. The press is still in the black box (input logging, see Conventions), and the green LED still gives press feedback (`ACK_PRESS` is also a press edge, T10). Same in `WARNING` and `ALARM_ACK`. In `STANDBY` it is not ignored: it restarts the idle timer.
- **MODE_SHORT in `ALARM`:** ignored, stay in `ALARM`. Standby sleeps the CPU, and an alarm needs an instant response (§8). Also ignored in `WARNING` and `ALARM_ACK`, to keep the invariant "`STANDBY` ⇒ level NORMAL".
- **LEVEL_CHANGED in `SLEEP`:** cannot arrive. In deep sleep the CPU and the sensors are off, and nobody computes a level. Written as `ignored` so the table has no hole. After the wake, the first analysis window gives a fresh level: if it is not NORMAL, `STANDBY` leaves at once (W/A cells of the `STANDBY` row).
- **CHORD_HANG / CHORD_CRASH in every state:** the test faults work in every awake state (`LOG_EVENT` first, so the black box shows the cause before the hang or the crash). In `SLEEP` they cannot arrive. In `ALARM` the chord's first press is an `ACK_PRESS` (ADR-005 amendment, accepted side effect), so the device is already in `ALARM_ACK` when the chord event arrives; both rows give the same result anyway.
- **The deep-sleep wake press is consumed:** the press that woke the chip becomes the `WAKE(ext1_mask)` event only. It must not also become `ACK_PRESS` / `MODE_SHORT`: a MODE wake press would otherwise toggle `STANDBY` → `NORMAL` at once. Implementation (T16): the button decoder starts with "already held" for any button that is down at boot and emits nothing until that button is released; the sleep path waits for release before sleeping (ADR-004).

### Decisions (confirmed by the user 2026-11-29)

1. `MODE_SHORT` is ignored in `WARNING` too (not only in `ALARM`): standby only from `NORMAL`.
2. A warning level in `STANDBY` goes to `WARNING` with the active rate, like an alarm.
3. The alarm is not latched: an unacknowledged `ALARM` follows the level down.
4. `ACK_PRESS` in `STANDBY` restarts the idle timer ("nothing happens for 60 s", §8).

## LED table

Patterns: green 1 Hz (500/500) or 0.5 Hz (100/1900); red 5 Hz (100/100) or solid; blue = load (LEDC duty); off.

| State | Green | Yellow | Red | Blue |
|---|---|---|---|---|
| `NORMAL` | 500/500 | off | off | load |
| `WARNING` | 500/500 | on | off | load |
| `ALARM` | 500/500 | off | 100/100 | load |
| `ALARM_ACK` | 500/500 | off | on | load |
| `STANDBY` | 100/1900 | off | off | off (T15 decision, see below) |
| `SLEEP` | off | off | off | off |

- Blink phase = `now_ms % period`, ON first (`(now_ms % 1000) < 500`). A press edge restarts green's ON phase (§9 feedback, ADR-005) by shifting the phase origin.
- Blue is off in `STANDBY` (learner's decision 2026-11-30, a deviation from §5): LEDC stops its PWM during light sleep, so blue could only flicker in the ~5 % awake time, and keeping LEDC alive would keep a fast clock running through every sleep. Any vibration above the warning level leaves `STANDBY` within 300 ms, and blue works again.
- Yellow is off in `ALARM` and `ALARM_ACK`: red says more, and two warning colours at once read as noise.
- Blue = load in every awake state; the 10 mg noise floor (T08) maps to duty 0.

Decision, yellow in `ALARM_ACK` while a warning level exists (user, 2026-11-29): **off**. The solid red already says "acknowledged, not over yet", and `indicator_update()` gets the state, not the level, so no extra input is needed.

### Overlays (owned by `indicator`, not states)

- Chord feedback: yellow while both buttons are held ≥ 3 s, red ≥ 6 s.
- Reset-code flashes after a fault reboot: red flashes `esp_reset_reason()` times.
- Priority: an overlay replaces only the LED it uses (chord: yellow and red; reset code: red). The other LEDs keep the state pattern, so green still says "alive".
- T12 details (Claude, on the user's "do it for me"; flash timing = ADR-003 / T14, user's choice 2026-11-29):
  - Chord 3–6 s: yellow on, red off ("release now = hang"); ≥ 6 s: red on, yellow off ("release now = crash"). The chord wins over the reset code.
  - Reset code: flash k is on for [k·500, k·500 + 200) ms, then red stays off for a 1 s pause; shown once, then red belongs to the state again.
  - The red alarm blink starts ON at the moment `ALARM` is entered (phase origin = entry time), so the reaction is visible at once.
  - `SLEEP`: everything off, overlays too.

## Diagram

Only state changes are drawn (19 cells, 18 arrows: `STANDBY` → `SLEEP` carries two events). Self-loops (`stay / …`) and `ignored` cells are in the table only. `lvl` = the level carried by `LEVEL_CHANGED`.

```mermaid
stateDiagram-v2
    [*] --> SLEEP : monitor_fsm_init()
    SLEEP --> NORMAL : BOOT / SET_RATE_ACTIVE, LOG
    SLEEP --> STANDBY : WAKE / SET_RATE_STANDBY, RESTART_IDLE, LOG

    NORMAL --> WARNING : lvl W / LOG
    NORMAL --> ALARM : lvl A / LOG
    NORMAL --> STANDBY : MODE_SHORT / SET_RATE_STANDBY, RESTART_IDLE, LOG
    NORMAL --> SLEEP : MODE_LONG / LOG, ENTER_DEEP_SLEEP

    WARNING --> NORMAL : lvl N / LOG
    WARNING --> ALARM : lvl A / LOG
    WARNING --> SLEEP : MODE_LONG / LOG, ENTER_DEEP_SLEEP

    ALARM --> ALARM_ACK : ACK_PRESS / LOG
    ALARM --> WARNING : lvl W / LOG
    ALARM --> NORMAL : lvl N / LOG

    ALARM_ACK --> NORMAL : lvl N / LOG
    ALARM_ACK --> ALARM : lvl A / LOG

    STANDBY --> NORMAL : MODE_SHORT / SET_RATE_ACTIVE, LOG
    STANDBY --> WARNING : lvl W / SET_RATE_ACTIVE, LOG
    STANDBY --> ALARM : lvl A / SET_RATE_ACTIVE, LOG
    STANDBY --> SLEEP : MODE_LONG or IDLE_TIMEOUT / LOG, ENTER_DEEP_SLEEP
```

Abbreviations in the diagram: `LOG` = `LOG_EVENT`, `RESTART_IDLE` = `RESTART_IDLE_TIMER`.
