#include <stdbool.h>
#include <stdio.h>
#include "unity.h"
#include "monitor_fsm.h"

/*
 * Tests for monitor_fsm (TASKS.md T12 step 2). The expected behaviour is docs/fsm.md, written here
 * a second time, independently of monitor_fsm.c: a test that read the code's own table would only
 * prove the table equals itself.
 *
 * X-macro: the list below is written once and expanded twice, into one test function per cell
 * and into an array that the full-grid test walks.
 *   EV(from, event, to, actions)    a non-LEVEL_CHANGED cell
 *   LV(from, level, to, actions)    a LEVEL_CHANGED cell for one new level
 * `to` == `from` means "stay / actions". Every cell not listed must be ignored.
 */

#define A_LOG FSM_ACT_LOG_EVENT
#define A_ACT FSM_ACT_SET_RATE_ACTIVE
#define A_STBY FSM_ACT_SET_RATE_STANDBY
#define A_IDLE FSM_ACT_RESTART_IDLE_TIMER
#define A_DUMP FSM_ACT_DUMP_BLACKBOX
#define A_HANG FSM_ACT_SIMULATE_HANG
#define A_CRASH FSM_ACT_SIMULATE_CRASH
#define A_DEEP FSM_ACT_ENTER_DEEP_SLEEP

#define FSM_CELLS(EV, LV)                                                                                              \
    /* NORMAL */                                                                                                       \
    LV(NORMAL, WARNING, WARNING, A_LOG)                                                                                \
    LV(NORMAL, ALARM, ALARM, A_LOG)                                                                                    \
    EV(NORMAL, MODE_SHORT, STANDBY, A_LOG | A_STBY | A_IDLE)                                                           \
    EV(NORMAL, MODE_DOUBLE, NORMAL, A_DUMP)                                                                            \
    EV(NORMAL, MODE_LONG, SLEEP, A_LOG | A_DEEP)                                                                       \
    EV(NORMAL, CHORD_HANG, NORMAL, A_LOG | A_HANG)                                                                     \
    EV(NORMAL, CHORD_CRASH, NORMAL, A_LOG | A_CRASH)                                                                   \
    /* WARNING */                                                                                                      \
    LV(WARNING, NORMAL, NORMAL, A_LOG)                                                                                 \
    LV(WARNING, ALARM, ALARM, A_LOG)                                                                                   \
    EV(WARNING, MODE_DOUBLE, WARNING, A_DUMP)                                                                          \
    EV(WARNING, MODE_LONG, SLEEP, A_LOG | A_DEEP)                                                                      \
    EV(WARNING, CHORD_HANG, WARNING, A_LOG | A_HANG)                                                                   \
    EV(WARNING, CHORD_CRASH, WARNING, A_LOG | A_CRASH)                                                                 \
    /* ALARM */                                                                                                        \
    LV(ALARM, NORMAL, NORMAL, A_LOG)                                                                                   \
    LV(ALARM, WARNING, WARNING, A_LOG)                                                                                 \
    EV(ALARM, ACK_PRESS, ALARM_ACK, A_LOG)                                                                             \
    EV(ALARM, MODE_DOUBLE, ALARM, A_DUMP)                                                                              \
    EV(ALARM, CHORD_HANG, ALARM, A_LOG | A_HANG)                                                                       \
    EV(ALARM, CHORD_CRASH, ALARM, A_LOG | A_CRASH)                                                                     \
    /* ALARM_ACK */                                                                                                    \
    LV(ALARM_ACK, NORMAL, NORMAL, A_LOG)                                                                               \
    LV(ALARM_ACK, ALARM, ALARM, A_LOG)                                                                                 \
    EV(ALARM_ACK, MODE_DOUBLE, ALARM_ACK, A_DUMP)                                                                      \
    EV(ALARM_ACK, CHORD_HANG, ALARM_ACK, A_LOG | A_HANG)                                                               \
    EV(ALARM_ACK, CHORD_CRASH, ALARM_ACK, A_LOG | A_CRASH)                                                             \
    /* STANDBY */                                                                                                      \
    LV(STANDBY, WARNING, WARNING, A_LOG | A_ACT)                                                                       \
    LV(STANDBY, ALARM, ALARM, A_LOG | A_ACT)                                                                           \
    EV(STANDBY, ACK_PRESS, STANDBY, A_IDLE)                                                                            \
    EV(STANDBY, MODE_SHORT, NORMAL, A_LOG | A_ACT)                                                                     \
    EV(STANDBY, MODE_DOUBLE, STANDBY, A_DUMP | A_IDLE)                                                                 \
    EV(STANDBY, MODE_LONG, SLEEP, A_LOG | A_DEEP)                                                                      \
    EV(STANDBY, CHORD_HANG, STANDBY, A_LOG | A_HANG)                                                                   \
    EV(STANDBY, CHORD_CRASH, STANDBY, A_LOG | A_CRASH)                                                                 \
    EV(STANDBY, IDLE_TIMEOUT, SLEEP, A_LOG | A_DEEP)                                                                   \
    /* SLEEP */                                                                                                        \
    EV(SLEEP, BOOT, NORMAL, A_LOG | A_ACT)                                                                             \
    EV(SLEEP, WAKE, STANDBY, A_LOG | A_STBY | A_IDLE)

/* ---------- helpers ---------- */

/* Put the FSM straight into `state`. The struct is public, so a test may do this; the firmware
 * only ever gets there through events. */
static monitor_fsm_t fsm_in(fsm_state_t state)
{
    monitor_fsm_t f;
    monitor_fsm_init(&f);
    f.state = state;
    return f;
}

static fsm_event_t ev_of(fsm_event_type_t type)
{
    fsm_event_t e = {.type = type, .level = FSM_LVL_NORMAL};
    return e;
}

static fsm_event_t lvl_of(fsm_level_t level)
{
    fsm_event_t e = {.type = FSM_EV_LEVEL_CHANGED, .level = level};
    return e;
}

static void check(fsm_state_t from, fsm_event_t e, fsm_state_t to, fsm_action_set_t actions)
{
    monitor_fsm_t f = fsm_in(from);
    fsm_actions_t r = monitor_fsm_handle(&f, e);
    TEST_ASSERT_EQUAL_INT(from, r.from);
    TEST_ASSERT_EQUAL_STRING(monitor_fsm_state_name(to), monitor_fsm_state_name(r.to));
    TEST_ASSERT_EQUAL_HEX32(actions, r.actions);
    TEST_ASSERT_EQUAL_INT(to, monitor_fsm_state(&f)); /* the FSM really moved (or stayed) */
}

/* ---------- one test per non-ignored cell (generated) ---------- */

#define GEN_EV_TEST(from, ev, to, acts)                                                                                \
    static void test_##from##_x_##ev(void)                                                                             \
    {                                                                                                                  \
        check(FSM_ST_##from, ev_of(FSM_EV_##ev), FSM_ST_##to, (acts));                                                 \
    }
#define GEN_LV_TEST(from, lvl, to, acts)                                                                               \
    static void test_##from##_x_LEVEL_##lvl(void)                                                                      \
    {                                                                                                                  \
        check(FSM_ST_##from, lvl_of(FSM_LVL_##lvl), FSM_ST_##to, (acts));                                              \
    }
FSM_CELLS(GEN_EV_TEST, GEN_LV_TEST)

/* ---------- the whole grid: listed cells as expected, every other cell ignored ---------- */

typedef struct {
    fsm_state_t from;
    fsm_event_type_t type;
    fsm_level_t level;
    fsm_state_t to;
    fsm_action_set_t actions;
} cell_t;

#define GEN_EV_ROW(from, ev, to, acts) {FSM_ST_##from, FSM_EV_##ev, FSM_LVL_NORMAL, FSM_ST_##to, (acts)},
#define GEN_LV_ROW(from, lvl, to, acts) {FSM_ST_##from, FSM_EV_LEVEL_CHANGED, FSM_LVL_##lvl, FSM_ST_##to, (acts)},
static const cell_t CELLS[] = {FSM_CELLS(GEN_EV_ROW, GEN_LV_ROW)};
#define N_CELLS (sizeof(CELLS) / sizeof(CELLS[0]))

static const cell_t *find(fsm_state_t from, fsm_event_t e)
{
    for (size_t k = 0; k < N_CELLS; k++) {
        if (CELLS[k].from == from && CELLS[k].type == e.type &&
            (e.type != FSM_EV_LEVEL_CHANGED || CELLS[k].level == e.level)) {
            return &CELLS[k];
        }
    }
    return NULL;
}

static void test_the_list_has_the_35_cells_of_docs_fsm_md(void)
{
    TEST_ASSERT_EQUAL_UINT(35, N_CELLS);
}

/* 6 states × (9 events + 3 levels) = 72 lookups. Unlisted ones must keep the state and return no
 * action: this catches a cell the code has but docs/fsm.md does not. */
static void test_every_unlisted_cell_is_ignored(void)
{
    unsigned ignored = 0;
    for (int s = 0; s < FSM_STATE_COUNT; s++) {
        for (int t = 0; t < FSM_EVENT_COUNT; t++) {
            int n_lvl = (t == FSM_EV_LEVEL_CHANGED) ? FSM_LEVEL_COUNT : 1;
            for (int l = 0; l < n_lvl; l++) {
                fsm_event_t e = {.type = (fsm_event_type_t)t, .level = (fsm_level_t)l};
                const cell_t *c = find((fsm_state_t)s, e);
                fsm_state_t to = c ? c->to : (fsm_state_t)s;
                fsm_action_set_t acts = c ? c->actions : 0;
                char msg[64];
                snprintf(msg, sizeof msg, "%s x %s lvl %d", monitor_fsm_state_name((fsm_state_t)s),
                         monitor_fsm_event_name((fsm_event_type_t)t), l);
                monitor_fsm_t f = fsm_in((fsm_state_t)s);
                fsm_actions_t r = monitor_fsm_handle(&f, e);
                TEST_ASSERT_EQUAL_INT_MESSAGE(to, r.to, msg);
                TEST_ASSERT_EQUAL_HEX32_MESSAGE(acts, r.actions, msg);
                if (!c) {
                    ignored++;
                }
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT(72 - 35, ignored);
}

/* ---------- other behaviour ---------- */

static void test_init_starts_in_sleep_meaning_not_running(void)
{
    monitor_fsm_t f;
    monitor_fsm_init(&f);
    TEST_ASSERT_EQUAL_INT(FSM_ST_SLEEP, monitor_fsm_state(&f));
}

static void test_the_level_field_is_not_read_for_other_events(void)
{
    /* MODE_SHORT in NORMAL with a garbage level must still go to STANDBY. */
    monitor_fsm_t f = fsm_in(FSM_ST_NORMAL);
    fsm_event_t e = {.type = FSM_EV_MODE_SHORT, .level = (fsm_level_t)99};
    TEST_ASSERT_EQUAL_INT(FSM_ST_STANDBY, monitor_fsm_handle(&f, e).to);
}

static void test_names_for_logs(void)
{
    TEST_ASSERT_EQUAL_STRING("ALARM_ACK", monitor_fsm_state_name(FSM_ST_ALARM_ACK));
    TEST_ASSERT_EQUAL_STRING("IDLE_TIMEOUT", monitor_fsm_event_name(FSM_EV_IDLE_TIMEOUT));
    TEST_ASSERT_EQUAL_STRING("?", monitor_fsm_state_name(FSM_STATE_COUNT));
    TEST_ASSERT_EQUAL_STRING("?", monitor_fsm_event_name(FSM_EVENT_COUNT));
}

/* TASKS.md T12 step 2 scenario, through events only (no direct state writes). */
static void test_scenario_boot_warning_alarm_ack_normal_standby_normal(void)
{
    monitor_fsm_t f;
    monitor_fsm_init(&f);
    const struct {
        fsm_event_t e;
        fsm_state_t expect;
    } steps[] = {
        {{FSM_EV_BOOT, FSM_LVL_NORMAL}, FSM_ST_NORMAL},
        {{FSM_EV_LEVEL_CHANGED, FSM_LVL_WARNING}, FSM_ST_WARNING},
        {{FSM_EV_LEVEL_CHANGED, FSM_LVL_ALARM}, FSM_ST_ALARM},
        {{FSM_EV_MODE_SHORT, FSM_LVL_NORMAL}, FSM_ST_ALARM}, /* ignored: no standby in an alarm */
        {{FSM_EV_ACK_PRESS, FSM_LVL_NORMAL}, FSM_ST_ALARM_ACK},
        {{FSM_EV_LEVEL_CHANGED, FSM_LVL_WARNING}, FSM_ST_ALARM_ACK}, /* still acknowledged */
        {{FSM_EV_LEVEL_CHANGED, FSM_LVL_NORMAL}, FSM_ST_NORMAL},
        {{FSM_EV_MODE_SHORT, FSM_LVL_NORMAL}, FSM_ST_STANDBY},
        {{FSM_EV_MODE_SHORT, FSM_LVL_NORMAL}, FSM_ST_NORMAL},
    };
    for (size_t k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
        char msg[16];
        snprintf(msg, sizeof msg, "step %u", (unsigned)k);
        monitor_fsm_handle(&f, steps[k].e);
        TEST_ASSERT_EQUAL_INT_MESSAGE(steps[k].expect, monitor_fsm_state(&f), msg);
    }
}

void run_monitor_fsm_tests(void)
{
    UnitySetTestFile(__FILE__); // so failures point at this file
#define RUN_EV(from, ev, to, acts) RUN_TEST(test_##from##_x_##ev);
#define RUN_LV(from, lvl, to, acts) RUN_TEST(test_##from##_x_LEVEL_##lvl);
    FSM_CELLS(RUN_EV, RUN_LV)
    RUN_TEST(test_the_list_has_the_35_cells_of_docs_fsm_md);
    RUN_TEST(test_every_unlisted_cell_is_ignored);
    RUN_TEST(test_init_starts_in_sleep_meaning_not_running);
    RUN_TEST(test_the_level_field_is_not_read_for_other_events);
    RUN_TEST(test_names_for_logs);
    RUN_TEST(test_scenario_boot_warning_alarm_ack_normal_standby_normal);
}
