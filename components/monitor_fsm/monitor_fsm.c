/* monitor_fsm: the transition table of docs/fsm.md as const data (TASKS.md T12 step 1, ADR-006).
 * Hardware-free plain C11: no ESP-IDF, no FreeRTOS, no logging. */
#include "monitor_fsm.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>

/* One cell. The all-zero cell ({false, 0, 0}) must mean "ignored": C fills every cell a
 * designated initializer leaves out with zeros, and next = 0 would be FSM_ST_NORMAL. So a state
 * change is marked by `change`, never by next != 0. */
typedef struct {
    bool change;      /* false: stay in the current state (next is not used) */
    fsm_state_t next; /* the new state when change is true */
    fsm_action_set_t actions;
} fsm_cell_t;

/* Short action names, only inside this file, to keep the table readable. */
#define LOG FSM_ACT_LOG_EVENT
#define RATE_ACT FSM_ACT_SET_RATE_ACTIVE
#define RATE_STBY FSM_ACT_SET_RATE_STANDBY
#define IDLE FSM_ACT_RESTART_IDLE_TIMER
#define DUMP FSM_ACT_DUMP_BLACKBOX
#define HANG FSM_ACT_SIMULATE_HANG
#define CRASH FSM_ACT_SIMULATE_CRASH
#define DEEP FSM_ACT_ENTER_DEEP_SLEEP

#define GO(state, acts) {.change = true, .next = (state), .actions = (acts)}
#define STAY(acts) {.change = false, .next = FSM_ST_NORMAL, .actions = (acts)}

/* Every event except LEVEL_CHANGED. Cells left out are ignored (all zero). */
static const fsm_cell_t s_table[FSM_STATE_COUNT][FSM_EVENT_COUNT] = {
    [FSM_ST_NORMAL] =
        {
            [FSM_EV_MODE_SHORT] = GO(FSM_ST_STANDBY, LOG | RATE_STBY | IDLE),
            [FSM_EV_MODE_DOUBLE] = STAY(DUMP),
            [FSM_EV_MODE_LONG] = GO(FSM_ST_SLEEP, LOG | DEEP),
            [FSM_EV_CHORD_HANG] = STAY(LOG | HANG),
            [FSM_EV_CHORD_CRASH] = STAY(LOG | CRASH),
        },
    [FSM_ST_WARNING] =
        {
            [FSM_EV_MODE_DOUBLE] = STAY(DUMP),
            [FSM_EV_MODE_LONG] = GO(FSM_ST_SLEEP, LOG | DEEP),
            [FSM_EV_CHORD_HANG] = STAY(LOG | HANG),
            [FSM_EV_CHORD_CRASH] = STAY(LOG | CRASH),
        },
    [FSM_ST_ALARM] =
        {
            [FSM_EV_ACK_PRESS] = GO(FSM_ST_ALARM_ACK, LOG),
            [FSM_EV_MODE_DOUBLE] = STAY(DUMP),
            [FSM_EV_CHORD_HANG] = STAY(LOG | HANG),
            [FSM_EV_CHORD_CRASH] = STAY(LOG | CRASH),
        },
    [FSM_ST_ALARM_ACK] =
        {
            [FSM_EV_MODE_DOUBLE] = STAY(DUMP),
            [FSM_EV_CHORD_HANG] = STAY(LOG | HANG),
            [FSM_EV_CHORD_CRASH] = STAY(LOG | CRASH),
        },
    [FSM_ST_STANDBY] =
        {
            [FSM_EV_ACK_PRESS] = STAY(IDLE),
            [FSM_EV_MODE_SHORT] = GO(FSM_ST_NORMAL, LOG | RATE_ACT),
            [FSM_EV_MODE_DOUBLE] = STAY(DUMP | IDLE),
            [FSM_EV_MODE_LONG] = GO(FSM_ST_SLEEP, LOG | DEEP),
            [FSM_EV_CHORD_HANG] = STAY(LOG | HANG),
            [FSM_EV_CHORD_CRASH] = STAY(LOG | CRASH),
            [FSM_EV_IDLE_TIMEOUT] = GO(FSM_ST_SLEEP, LOG | DEEP),
        },
    [FSM_ST_SLEEP] =
        {
            [FSM_EV_BOOT] = GO(FSM_ST_NORMAL, LOG | RATE_ACT),
            [FSM_EV_WAKE] = GO(FSM_ST_STANDBY, LOG | RATE_STBY | IDLE),
        },
};

/* LEVEL_CHANGED has a guard (the new level), so it gets its own [state][level] table instead of
 * one cell. Its column in s_table stays all zero and is never read. */
static const fsm_cell_t s_level_table[FSM_STATE_COUNT][FSM_LEVEL_COUNT] = {
    [FSM_ST_NORMAL] =
        {
            [FSM_LVL_WARNING] = GO(FSM_ST_WARNING, LOG),
            [FSM_LVL_ALARM] = GO(FSM_ST_ALARM, LOG),
        },
    [FSM_ST_WARNING] =
        {
            [FSM_LVL_NORMAL] = GO(FSM_ST_NORMAL, LOG),
            [FSM_LVL_ALARM] = GO(FSM_ST_ALARM, LOG),
        },
    [FSM_ST_ALARM] =
        {
            [FSM_LVL_NORMAL] = GO(FSM_ST_NORMAL, LOG),
            [FSM_LVL_WARNING] = GO(FSM_ST_WARNING, LOG),
        },
    [FSM_ST_ALARM_ACK] =
        {
            [FSM_LVL_NORMAL] = GO(FSM_ST_NORMAL, LOG),
            [FSM_LVL_ALARM] = GO(FSM_ST_ALARM, LOG),
        },
    [FSM_ST_STANDBY] =
        {
            [FSM_LVL_WARNING] = GO(FSM_ST_WARNING, LOG | RATE_ACT),
            [FSM_LVL_ALARM] = GO(FSM_ST_ALARM, LOG | RATE_ACT),
        },
    /* FSM_ST_SLEEP: all ignored (nothing computes a level in deep sleep). */
};

static const char *const s_state_names[FSM_STATE_COUNT] = {
    [FSM_ST_NORMAL] = "NORMAL",       [FSM_ST_WARNING] = "WARNING", [FSM_ST_ALARM] = "ALARM",
    [FSM_ST_ALARM_ACK] = "ALARM_ACK", [FSM_ST_STANDBY] = "STANDBY", [FSM_ST_SLEEP] = "SLEEP",
};

static const char *const s_event_names[FSM_EVENT_COUNT] = {
    [FSM_EV_LEVEL_CHANGED] = "LEVEL_CHANGED",
    [FSM_EV_ACK_PRESS] = "ACK_PRESS",
    [FSM_EV_MODE_SHORT] = "MODE_SHORT",
    [FSM_EV_MODE_DOUBLE] = "MODE_DOUBLE",
    [FSM_EV_MODE_LONG] = "MODE_LONG",
    [FSM_EV_CHORD_HANG] = "CHORD_HANG",
    [FSM_EV_CHORD_CRASH] = "CHORD_CRASH",
    [FSM_EV_IDLE_TIMEOUT] = "IDLE_TIMEOUT",
    [FSM_EV_BOOT] = "BOOT",
    [FSM_EV_WAKE] = "WAKE",
};

void monitor_fsm_init(monitor_fsm_t *f)
{
    f->state = FSM_ST_SLEEP;
}

fsm_actions_t monitor_fsm_handle(monitor_fsm_t *f, fsm_event_t ev)
{
    fsm_actions_t out = {.from = f->state, .to = f->state, .actions = 0};

    /* An enum may hold any int: a bad value would read outside the table. assert() stops a debug
     * build at once; with NDEBUG the event is ignored instead. */
    bool in_range = (unsigned)f->state < FSM_STATE_COUNT && (unsigned)ev.type < FSM_EVENT_COUNT &&
                    (ev.type != FSM_EV_LEVEL_CHANGED || (unsigned)ev.level < FSM_LEVEL_COUNT);
    assert(in_range);
    if (!in_range) {
        return out;
    }

    const fsm_cell_t *cell =
        (ev.type == FSM_EV_LEVEL_CHANGED) ? &s_level_table[f->state][ev.level] : &s_table[f->state][ev.type];
    if (cell->change) {
        f->state = cell->next;
        out.to = cell->next;
    }
    out.actions = cell->actions;
    return out;
}

fsm_state_t monitor_fsm_state(const monitor_fsm_t *f)
{
    return f->state;
}

const char *monitor_fsm_state_name(fsm_state_t s)
{
    return ((unsigned)s < FSM_STATE_COUNT) ? s_state_names[s] : "?";
}

const char *monitor_fsm_event_name(fsm_event_type_t e)
{
    return ((unsigned)e < FSM_EVENT_COUNT) ? s_event_names[e] : "?";
}
