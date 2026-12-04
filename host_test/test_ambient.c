#include "unity.h"
#include "ambient.h"

/*
 * Tests for ambient (T18, §2): the temperature baseline the thresholds are relative to.
 * Numbers as in main/app_config.h: plausible 5..35 degC, default 21.30 degC, 20 windows, 0.1 degC steps.
 */

#define MIN_C 500
#define MAX_C 3500
#define DEFAULT_C 2130
#define LEARN_N 20U
#define STEP_C 10

static ambient_t make(void)
{
    const ambient_cfg_t cfg = {.min_centi = MIN_C,
                               .max_centi = MAX_C,
                               .default_centi = DEFAULT_C,
                               .learn_windows = LEARN_N,
                               .step_centi = STEP_C};
    ambient_t a;
    TEST_ASSERT_TRUE(ambient_init(&a, &cfg));
    return a;
}

/* Feeds the same mean until learning ends; returns the result of the last feed. */
static ambient_result_t learn(ambient_t *a, int32_t mean_centi)
{
    ambient_result_t r = AMBIENT_UNCHANGED;
    for (uint32_t i = 0; i < LEARN_N; i++) {
        r = ambient_feed(a, mean_centi, true);
    }
    return r;
}

static void test_init_rejects_a_bad_configuration(void)
{
    ambient_t a;
    ambient_cfg_t cfg = {.min_centi = MIN_C,
                         .max_centi = MAX_C,
                         .default_centi = DEFAULT_C,
                         .learn_windows = LEARN_N,
                         .step_centi = STEP_C};
    TEST_ASSERT_TRUE(ambient_init(&a, &cfg));
    TEST_ASSERT_FALSE(ambient_known(&a));

    cfg.default_centi = MAX_C + 1; /* a default that is itself not plausible */
    TEST_ASSERT_FALSE(ambient_init(&a, &cfg));
    cfg.default_centi = DEFAULT_C;
    cfg.learn_windows = 0U;
    TEST_ASSERT_FALSE(ambient_init(&a, &cfg));
    cfg.learn_windows = LEARN_N;
    cfg.step_centi = 0;
    TEST_ASSERT_FALSE(ambient_init(&a, &cfg));
}

static void test_not_known_until_the_last_learning_window(void)
{
    ambient_t a = make();
    for (uint32_t i = 0; i + 1U < LEARN_N; i++) {
        TEST_ASSERT_EQUAL_INT(AMBIENT_UNCHANGED, ambient_feed(&a, 2295, true));
        TEST_ASSERT_FALSE(ambient_known(&a));
    }
    TEST_ASSERT_EQUAL_INT(AMBIENT_MEASURED, ambient_feed(&a, 2295, true));
    TEST_ASSERT_TRUE(ambient_known(&a));
    TEST_ASSERT_EQUAL_INT32(2295, ambient_value(&a));
}

static void test_learned_value_is_the_mean_of_the_windows(void)
{
    ambient_t a = make();
    /* 10 windows at 22.00 and 10 at 23.00 degC: mean 22.50. */
    for (uint32_t i = 0; i < LEARN_N; i++) {
        (void)ambient_feed(&a, (i < LEARN_N / 2U) ? 2200 : 2300, true);
    }
    TEST_ASSERT_EQUAL_INT32(2250, ambient_value(&a));
}

static void test_implausible_mean_gives_the_default(void)
{
    ambient_t hot = make();
    TEST_ASSERT_EQUAL_INT(AMBIENT_DEFAULTED, learn(&hot, 6000)); /* switched on next to a hot machine */
    TEST_ASSERT_EQUAL_INT32(DEFAULT_C, ambient_value(&hot));

    ambient_t cold = make();
    TEST_ASSERT_EQUAL_INT(AMBIENT_DEFAULTED, learn(&cold, -4000)); /* sensor fault */
    TEST_ASSERT_EQUAL_INT32(DEFAULT_C, ambient_value(&cold));

    ambient_t edge = make();
    TEST_ASSERT_EQUAL_INT(AMBIENT_MEASURED, learn(&edge, MAX_C)); /* the limits themselves are plausible */
    TEST_ASSERT_EQUAL_INT32(MAX_C, ambient_value(&edge));
}

static void test_never_goes_up(void)
{
    ambient_t a = make();
    (void)learn(&a, 2200);
    TEST_ASSERT_EQUAL_INT(AMBIENT_UNCHANGED, ambient_feed(&a, 2201, true));
    TEST_ASSERT_EQUAL_INT(AMBIENT_UNCHANGED, ambient_feed(&a, 3400, true)); /* a hot machine */
    TEST_ASSERT_EQUAL_INT32(2200, ambient_value(&a));
}

static void test_goes_down_only_in_whole_steps(void)
{
    ambient_t a = make();
    (void)learn(&a, 2200);
    TEST_ASSERT_EQUAL_INT(AMBIENT_UNCHANGED, ambient_feed(&a, 2191, true)); /* 0.09 degC colder: noise */
    TEST_ASSERT_EQUAL_INT32(2200, ambient_value(&a));
    TEST_ASSERT_EQUAL_INT(AMBIENT_LOWERED, ambient_feed(&a, 2190, true)); /* exactly one step */
    TEST_ASSERT_EQUAL_INT32(2190, ambient_value(&a));
    TEST_ASSERT_EQUAL_INT(AMBIENT_LOWERED, ambient_feed(&a, 2100, true)); /* several steps at once */
    TEST_ASSERT_EQUAL_INT32(2100, ambient_value(&a));
}

static void test_does_not_go_down_when_the_caller_forbids_it(void)
{
    ambient_t a = make();
    (void)learn(&a, 2200);
    /* The temperature level is WARNING or ALARM: the baseline must hold still. */
    TEST_ASSERT_EQUAL_INT(AMBIENT_UNCHANGED, ambient_feed(&a, 2000, false));
    TEST_ASSERT_EQUAL_INT32(2200, ambient_value(&a));
}

static void test_one_wrong_reading_cannot_pull_it_below_the_floor(void)
{
    ambient_t a = make();
    (void)learn(&a, 2200);
    TEST_ASSERT_EQUAL_INT(AMBIENT_LOWERED, ambient_feed(&a, -4000, true)); /* a glitch read as -40 degC */
    TEST_ASSERT_EQUAL_INT32(MIN_C, ambient_value(&a));
    /* At the floor nothing changes any more, so the caller is not told "lowered" every window. */
    TEST_ASSERT_EQUAL_INT(AMBIENT_UNCHANGED, ambient_feed(&a, -4000, true));
    TEST_ASSERT_EQUAL_INT32(MIN_C, ambient_value(&a));
}

static void test_restore_keeps_a_plausible_value_and_skips_learning(void)
{
    ambient_t a = make();
    TEST_ASSERT_TRUE(ambient_restore(&a, 2265));
    TEST_ASSERT_TRUE(ambient_known(&a));
    TEST_ASSERT_EQUAL_INT32(2265, ambient_value(&a));
    /* Warmer after the reset (the machine is hot): not learned again, not raised. */
    TEST_ASSERT_EQUAL_INT(AMBIENT_UNCHANGED, learn(&a, 3000));
    TEST_ASSERT_EQUAL_INT32(2265, ambient_value(&a));
}

static void test_restore_refuses_an_implausible_value(void)
{
    ambient_t a = make();
    TEST_ASSERT_FALSE(ambient_restore(&a, 9000));
    TEST_ASSERT_FALSE(ambient_known(&a));
    TEST_ASSERT_EQUAL_INT(AMBIENT_MEASURED, learn(&a, 2200)); /* learned again instead */
    TEST_ASSERT_EQUAL_INT32(2200, ambient_value(&a));
}

void run_ambient_tests(void)
{
    UnitySetTestFile(__FILE__); // so failures point at this file
    RUN_TEST(test_init_rejects_a_bad_configuration);
    RUN_TEST(test_not_known_until_the_last_learning_window);
    RUN_TEST(test_learned_value_is_the_mean_of_the_windows);
    RUN_TEST(test_implausible_mean_gives_the_default);
    RUN_TEST(test_never_goes_up);
    RUN_TEST(test_goes_down_only_in_whole_steps);
    RUN_TEST(test_does_not_go_down_when_the_caller_forbids_it);
    RUN_TEST(test_one_wrong_reading_cannot_pull_it_below_the_floor);
    RUN_TEST(test_restore_keeps_a_plausible_value_and_skips_learning);
    RUN_TEST(test_restore_refuses_an_implausible_value);
}
