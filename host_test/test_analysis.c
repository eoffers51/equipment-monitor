#include <math.h>
#include <stdio.h>
#include "unity.h"
#include "analysis.h"

/*
 * Tests for the analysis component (TASKS.md T08, §2): gravity removal, window RMS, temperature mean.
 * Signals are synthetic and fed at the real rate (1000 Hz, 50 ms windows), so the filter sees
 * exactly what it will see on the board.
 */

#define RATE_HZ 1000U
#define WINDOW_MS 50U
#define WINDOW_N 50U /* RATE_HZ × WINDOW_MS / 1000 */
#define SETTLE_S 2U  /* the gravity estimate gets ~8 time constants (0.256 s each) to settle */

#define SINE_AMP 1000.0
#define SINE_HZ 50.0
#define SINE_RMS (SINE_AMP / 1.41421356) /* 707.1 LSB */
#define ONE_PERCENT (SINE_RMS / 100.0)

static const double TWO_PI = 6.283185307179586;

/* One sample of a sine on one axis at sample index i, rounded to whole LSB like the real sensor. */
static int32_t sine_at(uint32_t i, double amp, double hz)
{
    return (int32_t)lround(amp * sin(TWO_PI * hz * (double)i / (double)RATE_HZ));
}

/* Feeds `seconds` of a signal (x = sine + dc_x, constant y and z) and returns the last window's result.
 * Fails the test if any window does not hold exactly WINDOW_N samples. */
static analysis_result_t feed_seconds(analysis_t *a, uint32_t *i, uint32_t seconds, double amp, int32_t dc_x, int32_t y,
                                      int32_t z)
{
    analysis_result_t r = {0};
    for (uint32_t k = 0; k < seconds * RATE_HZ; k++, (*i)++) {
        analysis_feed_accel(a, sine_at(*i, amp, SINE_HZ) + dc_x, y, z);
        if (analysis_window_ready(a, &r)) {
            TEST_ASSERT_EQUAL_UINT32(WINDOW_N, r.n_accel);
        }
    }
    return r;
}

/* Checks every window over one more second against the expected RMS (± tol LSB). */
static void expect_rms_for_one_second(analysis_t *a, uint32_t *i, double amp, int32_t dc_x, int32_t y, int32_t z,
                                      double expected, double tol)
{
    analysis_result_t r;
    for (uint32_t k = 0; k < RATE_HZ; k++, (*i)++) {
        analysis_feed_accel(a, sine_at(*i, amp, SINE_HZ) + dc_x, y, z);
        if (analysis_window_ready(a, &r) && fabs((double)r.rms_lsb - expected) > tol) {
            char msg[96];
            snprintf(msg, sizeof msg, "window at sample %lu: rms %.2f LSB, expected %.2f +- %.2f", (unsigned long)*i,
                     (double)r.rms_lsb, expected, tol);
            TEST_FAIL_MESSAGE(msg);
        }
    }
}

/* --- window bookkeeping --- */

static void test_window_is_ready_once_every_50_samples(void)
{
    analysis_t a;
    analysis_result_t r;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    for (uint32_t w = 0; w < 3; w++) {
        for (uint32_t k = 0; k < WINDOW_N - 1U; k++) {
            analysis_feed_accel(&a, 0, 0, 16384);
            TEST_ASSERT_FALSE(analysis_window_ready(&a, &r));
        }
        analysis_feed_accel(&a, 0, 0, 16384);
        TEST_ASSERT_TRUE(analysis_window_ready(&a, &r));
        TEST_ASSERT_EQUAL_UINT32(WINDOW_N, r.n_accel);
        TEST_ASSERT_FALSE(analysis_window_ready(&a, &r)); /* exactly once, then the next window starts */
    }
}

/* --- constant input: no vibration, any orientation --- */

static void test_flat_board_reads_zero_from_the_first_window(void)
{
    analysis_t a;
    uint32_t i = 0;
    analysis_result_t r;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    for (uint32_t k = 0; k < WINDOW_N; k++) {
        analysis_feed_accel(&a, 0, 0, 16384);
    }
    TEST_ASSERT_TRUE(analysis_window_ready(&a, &r));
    TEST_ASSERT_UINT32_WITHIN(1, 0, r.rms_mg); /* the estimate is seeded with the first sample: no start-up spike */

    r = feed_seconds(&a, &i, SETTLE_S, 0.0, 0, 0, 16384);
    TEST_ASSERT_UINT32_WITHIN(1, 0, r.rms_mg);
}

static void test_tilted_board_reads_zero(void)
{
    analysis_t a;
    uint32_t i = 0;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    /* 45° about y, plus a little on y: 1 g split over the axes, each with its own DC level */
    const analysis_result_t r = feed_seconds(&a, &i, SETTLE_S, 0.0, 11585, -900, 11585);
    TEST_ASSERT_UINT32_WITHIN(1, 0, r.rms_mg);
}

/* --- the 50 Hz sine of TASKS.md T08 step 2 --- */

static void test_sine_1000_lsb_gives_rms_707_within_1_percent(void)
{
    analysis_t a;
    uint32_t i = 0;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    (void)feed_seconds(&a, &i, SETTLE_S, SINE_AMP, 0, 0, 0);
    expect_rms_for_one_second(&a, &i, SINE_AMP, 0, 0, 0, SINE_RMS, ONE_PERCENT);
}

static void test_sine_reads_43_mg(void)
{
    analysis_t a;
    uint32_t i = 0;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    const analysis_result_t r = feed_seconds(&a, &i, SETTLE_S, SINE_AMP, 0, 0, 0);
    TEST_ASSERT_EQUAL_UINT32(43, r.rms_mg); /* 707 × 1000 / 16384 = 43.2 */
}

static void test_sine_on_top_of_1_g_gives_the_same_rms(void)
{
    analysis_t a;
    uint32_t i = 0;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    (void)feed_seconds(&a, &i, SETTLE_S, SINE_AMP, 16384, 0, 0);
    expect_rms_for_one_second(&a, &i, SINE_AMP, 16384, 0, 0, SINE_RMS, ONE_PERCENT);
}

static void test_sine_with_and_without_dc_match_to_half_an_lsb(void)
{
    analysis_t plain;
    analysis_t with_dc;
    uint32_t i = 0;
    uint32_t j = 0;
    analysis_init(&plain, RATE_HZ, WINDOW_MS);
    analysis_init(&with_dc, RATE_HZ, WINDOW_MS);
    const analysis_result_t r0 = feed_seconds(&plain, &i, SETTLE_S, SINE_AMP, 0, 0, 0);
    const analysis_result_t r1 = feed_seconds(&with_dc, &j, SETTLE_S, SINE_AMP, 16384, 0, 0);
    TEST_ASSERT_FLOAT_WITHIN(0.5f, r0.rms_lsb, r1.rms_lsb);
}

/* --- the filter follows a change of orientation --- */

static void test_tilt_step_settles_back_to_zero(void)
{
    analysis_t a;
    uint32_t i = 0;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    (void)feed_seconds(&a, &i, SETTLE_S, 0.0, 0, 0, 16384);

    /* Turn the board on its edge in one sample: z 1 g → 0, x 0 → 1 g. The first window must notice it... */
    analysis_result_t first = {0};
    for (uint32_t k = 0; k < WINDOW_N; k++) {
        analysis_feed_accel(&a, 16384, 0, 0);
    }
    TEST_ASSERT_TRUE(analysis_window_ready(&a, &first));
    TEST_ASSERT_GREATER_THAN_UINT32(100, first.rms_mg);

    /* ...and after a few seconds it is gone again: a tilt is not a vibration. */
    const analysis_result_t later = feed_seconds(&a, &i, 4, 0.0, 16384, 0, 0);
    TEST_ASSERT_UINT32_WITHIN(1, 0, later.rms_mg);
}

/* --- full scale: the biggest offset-corrected values the sampler can pass in --- */

static void test_full_scale_square_wave_on_all_axes(void)
{
    analysis_t a;
    analysis_result_t r = {0};
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    /* Raw ±32767 minus the board's z offset spans about ±35000 LSB on z; use ±35000 on every axis,
     * flipping sign each sample. The estimate stays near 0, so each axis contributes ~35000². */
    for (uint32_t k = 0; k < SETTLE_S * RATE_HZ; k++) {
        const int32_t v = (k % 2U == 0U) ? 35000 : -35000;
        analysis_feed_accel(&a, v, v, v);
        (void)analysis_window_ready(&a, &r);
    }
    const double expected = 35000.0 * 1.7320508; /* sqrt(3 × 35000²) = 60622 LSB */
    TEST_ASSERT_FLOAT_WITHIN((float)(expected / 100.0), (float)expected, r.rms_lsb);
}

/* --- temperature mean --- */

static void test_temperature_mean_of_a_known_list(void)
{
    static const int32_t temps[] = {2310, 2320, 2315, 2330, 2305, 2312, 2318, 2322}; /* sum 18532 */
    analysis_t a;
    analysis_result_t r;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    for (uint32_t k = 0; k < WINDOW_N; k++) {
        if (k < sizeof temps / sizeof temps[0]) {
            analysis_feed_temp(&a, temps[k]);
        }
        analysis_feed_accel(&a, 0, 0, 16384);
    }
    TEST_ASSERT_TRUE(analysis_window_ready(&a, &r));
    TEST_ASSERT_EQUAL_UINT32(8, r.n_temp);
    TEST_ASSERT_EQUAL_INT32(2317, r.temp_mean_centi); /* 18532 / 8 = 2316.5 → rounds up to 2317 */
}

static void test_negative_temperature_mean_rounds_to_nearest(void)
{
    analysis_t a;
    analysis_result_t r;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    analysis_feed_temp(&a, -1000);
    analysis_feed_temp(&a, -1003); /* mean −1001.5 → −1002 (truncation would give −1001) */
    for (uint32_t k = 0; k < WINDOW_N; k++) {
        analysis_feed_accel(&a, 0, 0, 16384);
    }
    TEST_ASSERT_TRUE(analysis_window_ready(&a, &r));
    TEST_ASSERT_EQUAL_INT32(-1002, r.temp_mean_centi);
}

static void test_temperature_sums_restart_each_window(void)
{
    analysis_t a;
    analysis_result_t r;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    analysis_feed_temp(&a, 9000);
    for (uint32_t k = 0; k < WINDOW_N; k++) {
        analysis_feed_accel(&a, 0, 0, 16384);
    }
    TEST_ASSERT_TRUE(analysis_window_ready(&a, &r));

    /* second window: no temperature at all */
    for (uint32_t k = 0; k < WINDOW_N; k++) {
        analysis_feed_accel(&a, 0, 0, 16384);
    }
    TEST_ASSERT_TRUE(analysis_window_ready(&a, &r));
    TEST_ASSERT_EQUAL_UINT32(0, r.n_temp);
    TEST_ASSERT_EQUAL_INT32(0, r.temp_mean_centi);
}

/* T15: switching to 10 Hz / 500 ms keeps the gravity estimate and drops the partial window. */
static void test_set_rate_keeps_gravity_and_starts_a_new_window(void)
{
    analysis_t a;
    analysis_result_t r;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    for (uint32_t k = 0; k < 10U; k++) { /* a partial 1 kHz window, board tilted 45 degrees */
        analysis_feed_accel(&a, 0, 11585, 11585);
    }
    analysis_set_rate(&a, 10U, 500U); /* 5 samples per window */
    for (uint32_t k = 0; k < 4U; k++) {
        analysis_feed_accel(&a, 0, 11585, 11585);
        TEST_ASSERT_FALSE(analysis_window_ready(&a, &r)); /* the 10 old samples were dropped */
    }
    analysis_feed_accel(&a, 0, 11585, 11585);
    TEST_ASSERT_TRUE(analysis_window_ready(&a, &r));
    TEST_ASSERT_EQUAL_UINT32(5U, r.n_accel);
    TEST_ASSERT_EQUAL_UINT32(0U, r.rms_mg); /* gravity kept: still no "vibration" */
}

/* Mutation guard: a plain re-init would also give 0 here (it re-seeds), so check the estimate
 * really survives: after set_rate, a sample 0.5 g away from the old gravity must show up. */
static void test_set_rate_does_not_reseed(void)
{
    analysis_t a;
    analysis_result_t r;
    analysis_init(&a, RATE_HZ, WINDOW_MS);
    analysis_feed_accel(&a, 0, 0, 16384); /* seeds est = (0, 0, 1 g) */
    analysis_set_rate(&a, 10U, 100U);     /* 1 sample per window */
    analysis_feed_accel(&a, 0, 0, 16384 + 8192);
    TEST_ASSERT_TRUE(analysis_window_ready(&a, &r));
    TEST_ASSERT_UINT32_WITHIN(5U, 498U, r.rms_mg); /* (8192 - 8192/256) / 16.384 = 498 mg */
}

void run_analysis_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_window_is_ready_once_every_50_samples);
    RUN_TEST(test_set_rate_keeps_gravity_and_starts_a_new_window);
    RUN_TEST(test_set_rate_does_not_reseed);
    RUN_TEST(test_flat_board_reads_zero_from_the_first_window);
    RUN_TEST(test_tilted_board_reads_zero);
    RUN_TEST(test_sine_1000_lsb_gives_rms_707_within_1_percent);
    RUN_TEST(test_sine_reads_43_mg);
    RUN_TEST(test_sine_on_top_of_1_g_gives_the_same_rms);
    RUN_TEST(test_sine_with_and_without_dc_match_to_half_an_lsb);
    RUN_TEST(test_tilt_step_settles_back_to_zero);
    RUN_TEST(test_full_scale_square_wave_on_all_axes);
    RUN_TEST(test_temperature_mean_of_a_known_list);
    RUN_TEST(test_negative_temperature_mean_rounds_to_nearest);
    RUN_TEST(test_temperature_sums_restart_each_window);
}
