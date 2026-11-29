#include <stdio.h>
#include "unity.h"
#include "threshold.h"

/*
 * Tests for threshold (TASKS.md T09, §2): hysteresis and the "> 200 ms continuously" qualification.
 * Most tests feed 1 ms steps, so every time below is exact to the millisecond; the window tests
 * feed 50 ms (active) and 500 ms (standby) like the firmware does.
 * Thresholds: the vibration numbers from TASKS.md, in mg.
 */

#define WARN_ON 150
#define WARN_OFF 120
#define ALARM_ON 300
#define ALARM_OFF 250
#define QUALIFY_MS 200U

#define REST 6 /* the learner's at-rest vibration, T08 */

typedef struct {
    uint32_t changes;           /* how many times the level changed */
    uint32_t last_change_at_ms; /* time of the last change, counted from the start of the run */
    threshold_level_t last_level;
} run_t;

static threshold_t make(void)
{
    threshold_t t;
    TEST_ASSERT_TRUE(threshold_init(&t, WARN_ON, WARN_OFF, ALARM_ON, ALARM_OFF, QUALIFY_MS));
    return t;
}

/* Feeds `value` for `ms` milliseconds in steps of `step_ms`, recording any level changes. */
static void feed_for(threshold_t *t, run_t *r, uint32_t *now_ms, int32_t value, uint32_t ms, uint32_t step_ms)
{
    for (uint32_t done = 0; done < ms; done += step_ms) {
        *now_ms += step_ms;
        threshold_level_t lvl;
        if (threshold_feed(t, value, step_ms, &lvl)) {
            r->changes++;
            r->last_change_at_ms = *now_ms;
            r->last_level = lvl;
        }
    }
}

/* --- setup --- */

static void test_init_rejects_a_ladder_out_of_order(void)
{
    threshold_t t;
    TEST_ASSERT_FALSE(threshold_init(&t, 120, 150, 300, 250, QUALIFY_MS)); /* warn on/off swapped */
    TEST_ASSERT_FALSE(threshold_init(&t, 150, 120, 250, 300, QUALIFY_MS)); /* alarm on/off swapped */
    TEST_ASSERT_FALSE(threshold_init(&t, 300, 120, 350, 250, QUALIFY_MS)); /* warn_on above alarm_off */
    TEST_ASSERT_TRUE(threshold_init(&t, 150, 120, 300, 250, QUALIFY_MS));
    TEST_ASSERT_EQUAL_INT(LEVEL_NORMAL, t.level);
}

/* --- spikes: TASKS.md T09 step 2 --- */

static void test_20_ms_spike_at_10x_alarm_on_changes_nothing(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, REST, 1000, 1);
    feed_for(&t, &r, &now, 10 * ALARM_ON, 20, 1); /* 3000 mg for 20 ms */
    feed_for(&t, &r, &now, REST, 1000, 1);
    TEST_ASSERT_EQUAL_UINT32(0, r.changes);
}

static void test_150_ms_exceedance_changes_nothing(void)
{
    /* §2 leaves 20-200 ms open (the "undefined zone"); this design ignores everything up to 200 ms. */
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 10 * ALARM_ON, 150, 1);
    feed_for(&t, &r, &now, REST, 1000, 1);
    TEST_ASSERT_EQUAL_UINT32(0, r.changes);
}

static void test_exactly_200_ms_is_not_longer_than_200_ms(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 10 * ALARM_ON, 200, 1);
    TEST_ASSERT_EQUAL_UINT32(0, r.changes);
}

static void test_250_ms_exceedance_raises_alarm_at_201_ms(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 10 * ALARM_ON, 250, 1);
    TEST_ASSERT_EQUAL_UINT32(1, r.changes);
    TEST_ASSERT_EQUAL_INT(LEVEL_ALARM, r.last_level); /* NORMAL -> ALARM directly, no WARNING step */
    TEST_ASSERT_EQUAL_UINT32(201, r.last_change_at_ms);
}

static void test_one_dip_restarts_the_qualification(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 400, 150, 1);
    feed_for(&t, &r, &now, 299, 1, 1); /* 1 ms just under alarm_on: "continuously" is broken for ALARM */
    feed_for(&t, &r, &now, 400, 150, 1);
    /* 301 ms >= warn_on without a break (299 is still above 150): WARNING, but not ALARM yet */
    TEST_ASSERT_EQUAL_UINT32(1, r.changes);
    TEST_ASSERT_EQUAL_INT(LEVEL_WARNING, r.last_level);
    feed_for(&t, &r, &now, 400, 100, 1); /* 250 ms >= alarm_on since the dip */
    TEST_ASSERT_EQUAL_INT(LEVEL_ALARM, r.last_level);
    TEST_ASSERT_EQUAL_UINT32(151U + 201U, r.last_change_at_ms); /* dip at ms 151, then 201 ms above again */
}

/* --- hysteresis --- */

static void test_warning_level_between_warn_on_and_alarm_on(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 200, 300, 1);
    TEST_ASSERT_EQUAL_UINT32(1, r.changes);
    TEST_ASSERT_EQUAL_INT(LEVEL_WARNING, r.last_level);
}

static void test_oscillating_between_alarm_off_and_alarm_on_stays_alarm(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 400, 300, 1); /* into ALARM */
    TEST_ASSERT_EQUAL_INT(LEVEL_ALARM, t.level);
    r.changes = 0;
    for (uint32_t k = 0; k < 50; k++) { /* 5 s of 260 / 290 mg, 50 ms each: inside the dead band */
        feed_for(&t, &r, &now, (k % 2U == 0U) ? 260 : 290, 50, 1);
    }
    TEST_ASSERT_EQUAL_UINT32(0, r.changes);
    TEST_ASSERT_EQUAL_INT(LEVEL_ALARM, t.level);
}

static void test_oscillating_across_alarm_on_from_normal_never_qualifies(void)
{
    /* 100 ms above, 100 ms below, for 5 s: the level must not climb in steps of 100 ms. */
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    for (uint32_t k = 0; k < 25; k++) {
        feed_for(&t, &r, &now, 400, 100, 1);
        feed_for(&t, &r, &now, REST, 100, 1);
    }
    TEST_ASSERT_EQUAL_UINT32(0, r.changes);
}

static void test_alarm_falls_to_warning_below_alarm_off(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 400, 300, 1);
    feed_for(&t, &r, &now, 200, 300, 1); /* under alarm_off, still over warn_off */
    TEST_ASSERT_EQUAL_INT(LEVEL_WARNING, r.last_level);
}

static void test_warning_falls_to_normal_below_warn_off(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 200, 300, 1);  /* WARNING */
    feed_for(&t, &r, &now, 130, 2000, 1); /* dead band 120..150: stays */
    TEST_ASSERT_EQUAL_INT(LEVEL_WARNING, t.level);
    feed_for(&t, &r, &now, 100, 300, 1);
    TEST_ASSERT_EQUAL_INT(LEVEL_NORMAL, r.last_level);
}

static void test_fast_drop_goes_from_alarm_straight_to_normal(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 400, 300, 1);
    r.changes = 0;
    feed_for(&t, &r, &now, REST, 300, 1);
    TEST_ASSERT_EQUAL_UINT32(1, r.changes);
    TEST_ASSERT_EQUAL_INT(LEVEL_NORMAL, r.last_level);
}

/* --- real window lengths --- */

static void test_50_ms_windows_change_on_the_5th_window_above(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, REST, 500, 50);
    const uint32_t first_above_at = now + 50U;
    feed_for(&t, &r, &now, 600, 500, 50);
    TEST_ASSERT_EQUAL_INT(LEVEL_ALARM, r.last_level);
    TEST_ASSERT_EQUAL_UINT32(first_above_at + 200U, r.last_change_at_ms); /* T09 Verified: 200-250 ms later */
}

static void test_standby_500_ms_window_raises_alarm_after_one_window(void)
{
    threshold_t t = make();
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, 600, 500, 500);
    TEST_ASSERT_EQUAL_UINT32(1, r.changes);
    TEST_ASSERT_EQUAL_INT(LEVEL_ALARM, r.last_level);
}

static void test_timers_saturate_instead_of_wrapping(void)
{
    threshold_t t = make();
    threshold_level_t lvl;
    TEST_ASSERT_TRUE(threshold_feed(&t, 600, UINT32_MAX, &lvl));  /* one huge step: ALARM */
    TEST_ASSERT_FALSE(threshold_feed(&t, 600, UINT32_MAX, &lvl)); /* a wrapped timer would be small again */
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, t.above_alarm_ms);
    TEST_ASSERT_EQUAL_INT(LEVEL_ALARM, t.level);
}

static void test_negative_temperatures_work(void)
{
    /* centi-°C below zero: a freezer at -20 °C, warn -15/-16, alarm -10/-11 °C */
    threshold_t t;
    TEST_ASSERT_TRUE(threshold_init(&t, -1500, -1600, -1000, -1100, QUALIFY_MS));
    run_t r = {0};
    uint32_t now = 0;
    feed_for(&t, &r, &now, -2000, 1000, 50);
    TEST_ASSERT_EQUAL_UINT32(0, r.changes);
    feed_for(&t, &r, &now, -1200, 300, 50);
    TEST_ASSERT_EQUAL_INT(LEVEL_WARNING, r.last_level);
}

static void test_level_names(void)
{
    TEST_ASSERT_EQUAL_STRING("NORMAL", threshold_level_name(LEVEL_NORMAL));
    TEST_ASSERT_EQUAL_STRING("WARNING", threshold_level_name(LEVEL_WARNING));
    TEST_ASSERT_EQUAL_STRING("ALARM", threshold_level_name(LEVEL_ALARM));
}

void run_threshold_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_init_rejects_a_ladder_out_of_order);
    RUN_TEST(test_20_ms_spike_at_10x_alarm_on_changes_nothing);
    RUN_TEST(test_150_ms_exceedance_changes_nothing);
    RUN_TEST(test_exactly_200_ms_is_not_longer_than_200_ms);
    RUN_TEST(test_250_ms_exceedance_raises_alarm_at_201_ms);
    RUN_TEST(test_one_dip_restarts_the_qualification);
    RUN_TEST(test_warning_level_between_warn_on_and_alarm_on);
    RUN_TEST(test_oscillating_between_alarm_off_and_alarm_on_stays_alarm);
    RUN_TEST(test_oscillating_across_alarm_on_from_normal_never_qualifies);
    RUN_TEST(test_alarm_falls_to_warning_below_alarm_off);
    RUN_TEST(test_warning_falls_to_normal_below_warn_off);
    RUN_TEST(test_fast_drop_goes_from_alarm_straight_to_normal);
    RUN_TEST(test_50_ms_windows_change_on_the_5th_window_above);
    RUN_TEST(test_standby_500_ms_window_raises_alarm_after_one_window);
    RUN_TEST(test_timers_saturate_instead_of_wrapping);
    RUN_TEST(test_negative_temperatures_work);
    RUN_TEST(test_level_names);
}
