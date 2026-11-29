#pragma once

/* monitor_fsm: the device state machine of docs/fsm.md (TASKS.md T11/T12, §3, §4, §8).
 * Hardware-free plain C11 (ADR-006): events in, next state + an action set out. It never touches
 * hardware, never logs and never waits; the control task executes the returned actions.
 * The caller owns the state (no malloc). */

#include <stdint.h>

typedef enum {
    FSM_ST_NORMAL = 0,
    FSM_ST_WARNING,
    FSM_ST_ALARM,
    FSM_ST_ALARM_ACK,
    FSM_ST_STANDBY,
    FSM_ST_SLEEP, /* deep sleep, and "not running yet": monitor_fsm_init() starts here */
    FSM_STATE_COUNT,
} fsm_state_t;

typedef enum {
    FSM_EV_LEVEL_CHANGED = 0, /* uses fsm_event_t.level */
    FSM_EV_ACK_PRESS,
    FSM_EV_MODE_SHORT,
    FSM_EV_MODE_DOUBLE,
    FSM_EV_MODE_LONG,
    FSM_EV_CHORD_HANG,
    FSM_EV_CHORD_CRASH,
    FSM_EV_IDLE_TIMEOUT,
    FSM_EV_BOOT, /* first event after a reset that was not a deep-sleep wake */
    FSM_EV_WAKE, /* first event after a deep-sleep wake */
    FSM_EVENT_COUNT,
} fsm_event_type_t;

/* Worst of vibration / temperature. Own enum, so this component does not depend on `analysis`;
 * the control task maps threshold_level_t onto it. */
typedef enum {
    FSM_LVL_NORMAL = 0,
    FSM_LVL_WARNING,
    FSM_LVL_ALARM,
    FSM_LEVEL_COUNT,
} fsm_level_t;

typedef struct {
    fsm_event_type_t type;
    fsm_level_t level; /* FSM_EV_LEVEL_CHANGED only, ignored otherwise */
} fsm_event_t;
/* The reset reason (BOOT) and the EXT1 pin mask (WAKE) are not in the event: no cell depends on
 * them. The control task logs them in the black box itself (input logging, docs/fsm.md). */

/* Actions are bits, so one transition can return several. The bit order IS the execution order:
 * the control task runs them from bit 0 upwards. LOG_EVENT comes first so the black box holds the
 * cause before a hang, a crash or deep sleep; the last three never return. */
typedef enum {
    FSM_ACT_LOG_EVENT = 1U << 0,
    FSM_ACT_SET_RATE_ACTIVE = 1U << 1,
    FSM_ACT_SET_RATE_STANDBY = 1U << 2,
    FSM_ACT_RESTART_IDLE_TIMER = 1U << 3,
    FSM_ACT_DUMP_BLACKBOX = 1U << 4,
    FSM_ACT_SIMULATE_HANG = 1U << 5,
    FSM_ACT_SIMULATE_CRASH = 1U << 6,
    FSM_ACT_ENTER_DEEP_SLEEP = 1U << 7,
} fsm_action_t;

typedef uint32_t fsm_action_set_t; /* OR of fsm_action_t; 0 = "ignored" (and from == to) */

typedef struct {
    fsm_state_t from;
    fsm_state_t to; /* == from for "stay" and "ignored" cells */
    fsm_action_set_t actions;
} fsm_actions_t;

typedef struct {
    fsm_state_t state;
} monitor_fsm_t;

/* State = FSM_ST_SLEEP ("not running"); the first event must be FSM_EV_BOOT or FSM_EV_WAKE. */
void monitor_fsm_init(monitor_fsm_t *f);

/* One event: look up the [state][event] cell, move to its next state, return what to do. */
fsm_actions_t monitor_fsm_handle(monitor_fsm_t *f, fsm_event_t ev);

fsm_state_t monitor_fsm_state(const monitor_fsm_t *f);

/* "NORMAL", "LEVEL_CHANGED", ...; "?" for an out-of-range value. For logs and the black-box dump. */
const char *monitor_fsm_state_name(fsm_state_t s);
const char *monitor_fsm_event_name(fsm_event_type_t e);
