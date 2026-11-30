#include <stdint.h>
#include <stdio.h>
#include "unity.h"
#include "indicator.h"

/*
 * Tests for indicator (TASKS.md T12 step 3). Time is just a number here: a test "jumps" to the
 * millisecond it wants to check, or steps 1 ms at a time through a sequence. No delays.
 * Expected patterns: docs/fsm.md LED table, overlays; flash code timing ADR-003 / T14.
 */

static const indicator_cfg_t CFG = {.hang_ms = 3000, .crash_ms = 6000};
static const indicator_overlay_t NO_OVL = {.chord_held_ms = 0};

static indicator_t ind_new(void)
{
    indicator_t ind;
    indicator_init(&ind, &CFG);
    return ind;
}

static indicator_leds_t at(indicator_t *ind, fsm_state_t s, uint32_t t)
{
    return indicator_update(ind, s, t, 77, NO_OVL);
}

/* 5 Hz alarm blink: ON first at the moment of entry, edges exactly at 100 / 200 ms. */
static void test_red_5_hz_in_alarm_starts_on_at_entry(void)
{
    indicator_t ind = ind_new();
    at(&ind, FSM_ST_NORMAL, 0);
    const uint32_t e = 12345; /* ALARM entered here */
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_ALARM, e).red);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_ALARM, e + 99).red);
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_ALARM, e + 100).red);
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_ALARM, e + 199).red);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_ALARM, e + 200).red);
}

/* 1 s of 1 ms steps in ALARM: 5 rising edges, 500 ms on in total. */
static void test_red_alarm_has_5_cycles_per_second(void)
{
    indicator_t ind = ind_new();
    at(&ind, FSM_ST_NORMAL, 0);
    unsigned rises = 0, on_ms = 0;
    bool prev = false;
    for (uint32_t t = 1000; t < 2000; t++) {
        bool r = at(&ind, FSM_ST_ALARM, t).red;
        rises += (r && !prev);
        on_ms += r;
        prev = r;
    }
    TEST_ASSERT_EQUAL_UINT(5, rises);
    TEST_ASSERT_EQUAL_UINT(500, on_ms);
}

static void test_state_table_yellow_red_blue(void)
{
    indicator_t ind = ind_new();
    indicator_leds_t l;
    l = at(&ind, FSM_ST_NORMAL, 10);
    TEST_ASSERT_FALSE(l.yellow);
    TEST_ASSERT_FALSE(l.red);
    TEST_ASSERT_EQUAL_UINT8(77, l.blue_duty);
    l = at(&ind, FSM_ST_WARNING, 20);
    TEST_ASSERT_TRUE(l.yellow);
    TEST_ASSERT_FALSE(l.red);
    l = at(&ind, FSM_ST_ALARM_ACK, 30);
    TEST_ASSERT_FALSE(l.yellow); /* user's decision: off in ALARM_ACK */
    TEST_ASSERT_TRUE(l.red);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_ALARM_ACK, 30 + 150).red); /* solid, no blink */
    l = at(&ind, FSM_ST_STANDBY, 40);
    TEST_ASSERT_FALSE(l.yellow);
    TEST_ASSERT_FALSE(l.red);
    TEST_ASSERT_EQUAL_UINT8(0, l.blue_duty); /* T15 decision: LEDC stops in light sleep, so blue is off */
}

static void test_sleep_is_all_off_even_with_an_overlay(void)
{
    indicator_t ind = ind_new();
    indicator_start_reset_code(&ind, 6, 0);
    indicator_overlay_t chord = {.chord_held_ms = 7000};
    indicator_leds_t l = indicator_update(&ind, FSM_ST_SLEEP, 0, 200, chord);
    TEST_ASSERT_FALSE(l.green);
    TEST_ASSERT_FALSE(l.yellow);
    TEST_ASSERT_FALSE(l.red);
    TEST_ASSERT_EQUAL_UINT8(0, l.blue_duty);
}

static void test_green_1_hz_active_and_100_of_2000_in_standby(void)
{
    indicator_t ind = ind_new();
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_NORMAL, 0).green);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_NORMAL, 499).green);
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_NORMAL, 500).green);
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_ALARM, 999).green); /* alive in an alarm too */
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_ALARM, 1000).green);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_STANDBY, 2099).green);
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_STANDBY, 2100).green);
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_STANDBY, 3999).green);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_STANDBY, 4000).green);
}

static void test_a_press_restarts_the_green_on_phase(void)
{
    indicator_t ind = ind_new();
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_NORMAL, 700).green); /* in the OFF half */
    indicator_note_press(&ind, 700);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_NORMAL, 700).green); /* the same ms: LED reacts */
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_NORMAL, 1199).green);
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_NORMAL, 1200).green);
}

/* 6 flashes (TASK_WDT): 200 on / 300 off, then 1 s off, once; green keeps blinking meanwhile. */
static void test_reset_code_6_flashes_then_back_to_the_state(void)
{
    indicator_t ind = ind_new();
    const uint32_t t0 = 50;
    indicator_start_reset_code(&ind, 6, t0);
    unsigned rises = 0, on_ms = 0, green_ms = 0;
    bool prev = false;
    for (uint32_t t = t0; t < t0 + 6 * 500 + 1000; t++) {
        indicator_leds_t l = at(&ind, FSM_ST_ALARM_ACK, t); /* state says red solid: the code wins */
        rises += (l.red && !prev);
        on_ms += l.red;
        green_ms += l.green;
        prev = l.red;
    }
    TEST_ASSERT_EQUAL_UINT(6, rises);
    TEST_ASSERT_EQUAL_UINT(6 * 200, on_ms);
    TEST_ASSERT_EQUAL_UINT(2000, green_ms);                      /* 4 s of green at 50 % */
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_ALARM_ACK, t0 + 4000).red); /* finished: solid again */
    TEST_ASSERT_EQUAL_UINT8(0, ind.reset_flashes);
}

static void test_reset_code_edges(void)
{
    indicator_t ind = ind_new();
    indicator_start_reset_code(&ind, 4, 0); /* PANIC */
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_NORMAL, 0).red);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_NORMAL, 199).red);
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_NORMAL, 200).red);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_NORMAL, 1500).red);  /* flash 4 */
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_NORMAL, 2000).red); /* pause */
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_NORMAL, 2999).red);
    TEST_ASSERT_EQUAL_UINT8(4, ind.reset_flashes);
    at(&ind, FSM_ST_NORMAL, 3000);
    TEST_ASSERT_EQUAL_UINT8(0, ind.reset_flashes);
}

static void test_chord_feedback_yellow_from_3_s_red_from_6_s(void)
{
    indicator_t ind = ind_new();
    indicator_overlay_t c = {.chord_held_ms = 2999};
    indicator_leds_t l = indicator_update(&ind, FSM_ST_ALARM_ACK, 10, 0, c);
    TEST_ASSERT_FALSE(l.yellow);
    TEST_ASSERT_TRUE(l.red); /* still the state's red */
    c.chord_held_ms = 3000;
    l = indicator_update(&ind, FSM_ST_ALARM_ACK, 11, 0, c);
    TEST_ASSERT_TRUE(l.yellow);
    TEST_ASSERT_FALSE(l.red);
    c.chord_held_ms = 6000;
    l = indicator_update(&ind, FSM_ST_NORMAL, 12, 0, c);
    TEST_ASSERT_FALSE(l.yellow);
    TEST_ASSERT_TRUE(l.red);
    TEST_ASSERT_EQUAL_INT(at(&ind, FSM_ST_NORMAL, 12).green, l.green); /* green untouched */
}

static void test_patterns_survive_the_32_bit_ms_wrap(void)
{
    indicator_t ind = ind_new();
    const uint32_t t0 = UINT32_MAX - 49; /* press 50 ms before the wrap */
    indicator_note_press(&ind, t0);
    TEST_ASSERT_TRUE(at(&ind, FSM_ST_NORMAL, t0 + 499).green); /* = 449 after the wrap */
    TEST_ASSERT_FALSE(at(&ind, FSM_ST_NORMAL, t0 + 500).green);
}

void run_indicator_tests(void)
{
    UnitySetTestFile(__FILE__); // so failures point at this file
    RUN_TEST(test_red_5_hz_in_alarm_starts_on_at_entry);
    RUN_TEST(test_red_alarm_has_5_cycles_per_second);
    RUN_TEST(test_state_table_yellow_red_blue);
    RUN_TEST(test_sleep_is_all_off_even_with_an_overlay);
    RUN_TEST(test_green_1_hz_active_and_100_of_2000_in_standby);
    RUN_TEST(test_a_press_restarts_the_green_on_phase);
    RUN_TEST(test_reset_code_6_flashes_then_back_to_the_state);
    RUN_TEST(test_reset_code_edges);
    RUN_TEST(test_chord_feedback_yellow_from_3_s_red_from_6_s);
    RUN_TEST(test_patterns_survive_the_32_bit_ms_wrap);
}
