#include <stdio.h>
#include <string.h>
#include "unity.h"
#include "button_decoder.h"

/*
 * Tests for button_decoder (TASKS.md T10 step 3, ADR-005 + amendment 2026-11-29).
 * The decoder is fed once per simulated 1 ms tick, exactly like the gptimer ISR will feed it.
 * Every event is recorded with the tick it came out at, so the tests check order AND timing.
 */

static const button_decoder_cfg_t CFG = {
    .debounce_samples = 8, .double_ms = 300, .long_ms = 2000, .hang_ms = 3000, .crash_ms = 6000};

#define MAX_EVENTS 128

typedef struct {
    btn_event_t ev[MAX_EVENTS];
    uint32_t at_ms[MAX_EVENTS];
    uint32_t n;
} log_t;

typedef struct {
    button_decoder_t dec;
    uint32_t now;
    log_t log;
} sim_t;

static void sim_init(sim_t *s, uint32_t start_ms)
{
    memset(s, 0, sizeof(*s));
    TEST_ASSERT_TRUE(button_decoder_init(&s->dec, &CFG));
    s->now = start_ms;
}

/* Hold both raw levels for `ms` ticks. */
static void hold(sim_t *s, bool ack, bool mode, uint32_t ms)
{
    for (uint32_t k = 0; k < ms; k++) {
        s->now++;
        const btn_event_t e = button_decoder_feed(&s->dec, ack, mode, s->now);
        if (e.type != BTN_NONE) {
            TEST_ASSERT_TRUE_MESSAGE(s->log.n < MAX_EVENTS, "event log full");
            s->log.ev[s->log.n] = e;
            s->log.at_ms[s->log.n] = s->now;
            s->log.n++;
        }
    }
}

static uint32_t count(const sim_t *s, btn_event_type_t type)
{
    uint32_t c = 0;
    for (uint32_t i = 0; i < s->log.n; i++) {
        c += (s->log.ev[i].type == type) ? 1U : 0U;
    }
    return c;
}

/* The whole event list must be exactly `expected` (in order). */
static void expect_sequence(const sim_t *s, const btn_event_type_t *expected, uint32_t n)
{
    char msg[160];
    int pos = snprintf(msg, sizeof msg, "got %lu events:", (unsigned long)s->log.n);
    for (uint32_t i = 0; i < s->log.n && pos < (int)sizeof msg - 16; i++) {
        pos += snprintf(msg + pos, sizeof msg - (size_t)pos, " %s", button_decoder_event_name(s->log.ev[i].type));
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(n, s->log.n, msg);
    for (uint32_t i = 0; i < n; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected[i], s->log.ev[i].type, msg);
    }
}

/* A clean press of one button: `down_ms` pressed, then `up_ms` released. */
static void press_ack(sim_t *s, uint32_t down_ms, uint32_t up_ms)
{
    hold(s, true, false, down_ms);
    hold(s, false, false, up_ms);
}

static void press_mode(sim_t *s, uint32_t down_ms, uint32_t up_ms)
{
    hold(s, false, true, down_ms);
    hold(s, false, false, up_ms);
}

/* --- setup and debounce --- */

static void test_init_rejects_bad_timings(void)
{
    button_decoder_t d;
    button_decoder_cfg_t bad = CFG;
    bad.debounce_samples = 0;
    TEST_ASSERT_FALSE(button_decoder_init(&d, &bad));
    bad = CFG;
    bad.hang_ms = 7000; /* hang after crash */
    TEST_ASSERT_FALSE(button_decoder_init(&d, &bad));
    TEST_ASSERT_TRUE(button_decoder_init(&d, &CFG));
}

static void test_nothing_happens_when_nobody_touches_it(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, false, false, 10000);
    TEST_ASSERT_EQUAL_UINT32(0, s.log.n);
}

static void test_7_ms_bounce_burst_gives_one_press_stamped_at_first_contact(void)
{
    sim_t s;
    sim_init(&s, 1000);
    const uint32_t first_contact = s.now + 1U;
    /* 7 ms of chatter: 1 down, 1 up, 2 down, 1 up, 1 down, 1 up, then firmly down */
    hold(&s, true, false, 1);
    hold(&s, false, false, 1);
    hold(&s, true, false, 2);
    hold(&s, false, false, 1);
    hold(&s, true, false, 1);
    hold(&s, false, false, 1);
    hold(&s, true, false, 200);
    /* release with its own bounce */
    hold(&s, false, false, 2);
    hold(&s, true, false, 1);
    hold(&s, false, false, 500);

    const btn_event_type_t want[] = {BTN_ACK_PRESS};
    expect_sequence(&s, want, 1);
    TEST_ASSERT_EQUAL_UINT32(first_contact, s.log.ev[0].t_edge_ms);
    /* the press counts from the last bounce: 7 ms of chatter + 8 identical samples */
    TEST_ASSERT_EQUAL_UINT32(first_contact + 7U + 7U, s.log.at_ms[0]);
}

static void test_noise_glitch_gives_nothing_and_leaves_no_stale_stamp(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, true, false, 2); /* 2 ms glitch: never 8 in a row */
    hold(&s, false, false, 1000);
    TEST_ASSERT_EQUAL_UINT32(0, s.log.n);

    const uint32_t real_contact = s.now + 1U;
    press_ack(&s, 100, 100);
    TEST_ASSERT_EQUAL_UINT32(1, s.log.n);
    TEST_ASSERT_EQUAL_UINT32(real_contact, s.log.ev[0].t_edge_ms); /* not the glitch at 1 ms */
}

static void test_clean_press_is_reported_exactly_8_ms_after_contact(void)
{
    sim_t s;
    sim_init(&s, 0);
    press_ack(&s, 100, 100);
    TEST_ASSERT_EQUAL_UINT32(1, s.log.n);
    TEST_ASSERT_EQUAL_UINT32(8, s.log.at_ms[0] - s.log.ev[0].t_edge_ms + 1U); /* 8 samples incl. the first */
}

/* --- ACK --- */

static void test_20_clean_ack_presses_give_20_ack_press(void)
{
    sim_t s;
    sim_init(&s, 0);
    for (int i = 0; i < 20; i++) {
        press_ack(&s, 80, 120);
    }
    TEST_ASSERT_EQUAL_UINT32(20, count(&s, BTN_ACK_PRESS));
    TEST_ASSERT_EQUAL_UINT32(20, s.log.n);
}

/* --- MODE --- */

static void test_mode_short_comes_after_the_double_press_window(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, false, true, 100);
    const uint32_t raw_release = s.now + 1U;
    hold(&s, false, false, 1000);

    const btn_event_type_t want[] = {BTN_MODE_PRESS, BTN_MODE_SHORT};
    expect_sequence(&s, want, 2);
    /* debounced release = raw release + 7, then > 300 ms */
    TEST_ASSERT_EQUAL_UINT32(raw_release + 7U + 301U, s.log.at_ms[1]);
}

static void test_20_single_mode_presses_give_20_press_and_20_short(void)
{
    sim_t s;
    sim_init(&s, 0);
    for (int i = 0; i < 20; i++) {
        press_mode(&s, 100, 500);
    }
    TEST_ASSERT_EQUAL_UINT32(20, count(&s, BTN_MODE_PRESS));
    TEST_ASSERT_EQUAL_UINT32(20, count(&s, BTN_MODE_SHORT));
    TEST_ASSERT_EQUAL_UINT32(40, s.log.n);
}

static void test_double_press_gives_press_press_double_and_no_short(void)
{
    sim_t s;
    sim_init(&s, 0);
    press_mode(&s, 100, 130); /* second press 130 ms after the first release */
    press_mode(&s, 80, 1000);

    const btn_event_type_t want[] = {BTN_MODE_PRESS, BTN_MODE_PRESS, BTN_MODE_DOUBLE};
    expect_sequence(&s, want, 3);
    TEST_ASSERT_EQUAL_UINT32(s.log.at_ms[1] + 1U, s.log.at_ms[2]); /* DOUBLE 1 ms after its PRESS: FIFO */
}

static void test_10_double_presses_give_10_double_and_0_short(void)
{
    sim_t s;
    sim_init(&s, 0);
    for (int i = 0; i < 10; i++) {
        press_mode(&s, 90, 150);
        press_mode(&s, 90, 700);
    }
    TEST_ASSERT_EQUAL_UINT32(10, count(&s, BTN_MODE_DOUBLE));
    TEST_ASSERT_EQUAL_UINT32(0, count(&s, BTN_MODE_SHORT));
    TEST_ASSERT_EQUAL_UINT32(20, count(&s, BTN_MODE_PRESS));
}

static void test_two_presses_400_ms_apart_give_two_shorts(void)
{
    sim_t s;
    sim_init(&s, 0);
    press_mode(&s, 100, 400);
    press_mode(&s, 100, 1000);
    const btn_event_type_t want[] = {BTN_MODE_PRESS, BTN_MODE_SHORT, BTN_MODE_PRESS, BTN_MODE_SHORT};
    expect_sequence(&s, want, 4);
}

static void test_mode_held_2500_ms_gives_one_long_and_no_short(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, false, true, 2500);
    hold(&s, false, false, 1000);
    const btn_event_type_t want[] = {BTN_MODE_PRESS, BTN_MODE_LONG};
    expect_sequence(&s, want, 2);
    TEST_ASSERT_EQUAL_UINT32(s.log.at_ms[0] + 2000U, s.log.at_ms[1]); /* 2000 ms after the debounced press */
}

static void test_long_is_cancelled_by_ack(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, false, true, 1000); /* MODE alone for 1 s */
    hold(&s, true, true, 300);   /* ACK joins briefly: a 0.3 s chord */
    hold(&s, false, true, 1500); /* MODE alone again, past 2 s in total */
    hold(&s, false, false, 1000);
    const btn_event_type_t want[] = {BTN_MODE_PRESS, BTN_ACK_PRESS};
    expect_sequence(&s, want, 2); /* no LONG, no SHORT, no chord event */
}

/* --- chords --- */

static void test_chord_4_s_gives_hang(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, true, true, 4000);
    hold(&s, false, false, 1000);
    TEST_ASSERT_EQUAL_UINT32(1, count(&s, BTN_CHORD_HANG));
    TEST_ASSERT_EQUAL_UINT32(0, count(&s, BTN_CHORD_CRASH));
    TEST_ASSERT_EQUAL_UINT32(0, count(&s, BTN_MODE_SHORT) + count(&s, BTN_MODE_LONG));
}

static void test_chord_7_s_gives_crash(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, true, true, 7000);
    hold(&s, false, false, 1000);
    TEST_ASSERT_EQUAL_UINT32(1, count(&s, BTN_CHORD_CRASH));
    TEST_ASSERT_EQUAL_UINT32(0, count(&s, BTN_CHORD_HANG));
    TEST_ASSERT_EQUAL_UINT32(0, count(&s, BTN_MODE_SHORT) + count(&s, BTN_MODE_LONG));
}

static void test_chord_released_at_2_s_gives_nothing(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, true, true, 2000);
    hold(&s, false, false, 1000);
    const btn_event_type_t want[] = {BTN_ACK_PRESS, BTN_MODE_PRESS};
    expect_sequence(&s, want, 2); /* both press edges, and nothing else */
}

static void test_chord_is_decided_when_the_first_button_is_released(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, true, true, 3500);
    hold(&s, true, false, 2000); /* MODE let go first, ACK stays down */
    TEST_ASSERT_EQUAL_UINT32(1, count(&s, BTN_CHORD_HANG));
    hold(&s, false, false, 1000);
    TEST_ASSERT_EQUAL_UINT32(1, count(&s, BTN_CHORD_HANG)); /* not a second time on the ACK release */
}

static void test_both_pressed_in_the_same_ms_both_get_delivered(void)
{
    sim_t s;
    sim_init(&s, 0);
    hold(&s, true, true, 100);
    hold(&s, false, false, 1000);
    TEST_ASSERT_EQUAL_UINT32(1, count(&s, BTN_ACK_PRESS));
    TEST_ASSERT_EQUAL_UINT32(1, count(&s, BTN_MODE_PRESS));
    TEST_ASSERT_EQUAL_UINT32(s.log.at_ms[0] + 1U, s.log.at_ms[1]);
    TEST_ASSERT_EQUAL_UINT32(0, s.dec.overflows);
}

static void test_chord_held_ms_counts_while_both_are_down(void)
{
    sim_t s;
    sim_init(&s, 0);
    TEST_ASSERT_EQUAL_UINT32(0, button_decoder_chord_held_ms(&s.dec));
    hold(&s, true, true, 1508); /* 8 ms debounce, then 1500 ms of chord */
    TEST_ASSERT_EQUAL_UINT32(1500, button_decoder_chord_held_ms(&s.dec));
    hold(&s, false, false, 20);
    TEST_ASSERT_EQUAL_UINT32(0, button_decoder_chord_held_ms(&s.dec));
}

/* --- clock wrap --- */

static void test_works_across_the_32_bit_ms_wrap(void)
{
    sim_t s;
    sim_init(&s, UINT32_MAX - 150U); /* the 49.7-day wrap happens during the press */
    press_mode(&s, 100, 130);
    press_mode(&s, 80, 1000);
    const btn_event_type_t want[] = {BTN_MODE_PRESS, BTN_MODE_PRESS, BTN_MODE_DOUBLE};
    expect_sequence(&s, want, 3);
}

/* T16: the press that woke the chip is consumed: held at start, released later, no event at all. */
static void test_mode_held_at_start_gives_nothing_even_after_2500_ms(void)
{
    sim_t s;
    sim_init(&s, 1000);
    button_decoder_start_held(&s.dec, false, true);
    hold(&s, false, true, 2500); /* longer than long_ms: still no LONG */
    hold(&s, false, false, 500); /* release: no SHORT */
    TEST_ASSERT_EQUAL_UINT32(0, s.log.n);
    TEST_ASSERT_TRUE(button_decoder_idle(&s.dec));
    hold(&s, false, true, 50); /* the NEXT press counts as usual */
    hold(&s, false, false, 400);
    const btn_event_type_t want[] = {BTN_MODE_PRESS, BTN_MODE_SHORT};
    expect_sequence(&s, want, 2);
}

static void test_ack_held_at_start_gives_no_press(void)
{
    sim_t s;
    sim_init(&s, 1000);
    button_decoder_start_held(&s.dec, true, false);
    hold(&s, true, false, 300);
    hold(&s, false, false, 100);
    TEST_ASSERT_EQUAL_UINT32(0, s.log.n);
    hold(&s, true, false, 50);
    TEST_ASSERT_EQUAL_UINT32(1, count(&s, BTN_ACK_PRESS));
}

static void test_chord_held_at_start_gives_no_hang(void)
{
    sim_t s;
    sim_init(&s, 1000);
    button_decoder_start_held(&s.dec, true, true);
    hold(&s, true, true, 4000);                                        /* would be a HANG if it were a real chord */
    TEST_ASSERT_EQUAL_UINT32(0, button_decoder_chord_held_ms(&s.dec)); /* no yellow/red overlay either */
    hold(&s, false, false, 500);
    TEST_ASSERT_EQUAL_UINT32(0, s.log.n);
    TEST_ASSERT_TRUE(button_decoder_idle(&s.dec));
}

static void test_nothing_held_at_start_changes_nothing(void)
{
    sim_t s;
    sim_init(&s, 1000);
    button_decoder_start_held(&s.dec, false, false);
    press_ack(&s, 50, 50);
    TEST_ASSERT_EQUAL_UINT32(1, count(&s, BTN_ACK_PRESS));
}

/* T15: idle = nothing in progress. Light sleep may only start then. */
static void test_idle_only_when_nothing_is_in_progress(void)
{
    sim_t s;
    sim_init(&s, 1000);
    TEST_ASSERT_TRUE(button_decoder_idle(&s.dec)); /* just initialised: quiet and released */

    hold(&s, false, true, 1); /* first raw contact: debounce has started */
    TEST_ASSERT_FALSE(button_decoder_idle(&s.dec));
    hold(&s, false, true, 99); /* debounced and held */
    TEST_ASSERT_FALSE(button_decoder_idle(&s.dec));

    hold(&s, false, false, 20); /* released and debounced, but the 300 ms double window runs */
    TEST_ASSERT_FALSE(button_decoder_idle(&s.dec));
    TEST_ASSERT_EQUAL_UINT32(0, count(&s, BTN_MODE_SHORT));

    hold(&s, false, false, 400); /* window over: SHORT delivered, FIFO empty, lines quiet */
    TEST_ASSERT_EQUAL_UINT32(1, count(&s, BTN_MODE_SHORT));
    TEST_ASSERT_TRUE(button_decoder_idle(&s.dec));
}

static void test_not_idle_while_events_wait_in_the_fifo(void)
{
    sim_t s;
    sim_init(&s, 1000);
    /* Both pressed in the same ms: both PRESS events are due on tick 8, but feed() returns one per
     * tick, so after tick 8 the second still waits in the FIFO. */
    hold(&s, true, true, 8);
    TEST_ASSERT_EQUAL_UINT32(1, s.log.n);
    TEST_ASSERT_EQUAL_UINT8(1, s.dec.fifo_count);
    TEST_ASSERT_FALSE(button_decoder_idle(&s.dec));
    /* A chord shorter than hang_ms gives no event on release (see the 2 s chord test), so 20 ms after
     * the release (8 to debounce + 8 quiet) nothing is in progress any more. */
    hold(&s, false, false, 20);
    TEST_ASSERT_EQUAL_UINT32(2, s.log.n);
    TEST_ASSERT_TRUE(button_decoder_idle(&s.dec));
}

void run_button_decoder_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_init_rejects_bad_timings);
    RUN_TEST(test_idle_only_when_nothing_is_in_progress);
    RUN_TEST(test_mode_held_at_start_gives_nothing_even_after_2500_ms);
    RUN_TEST(test_ack_held_at_start_gives_no_press);
    RUN_TEST(test_chord_held_at_start_gives_no_hang);
    RUN_TEST(test_nothing_held_at_start_changes_nothing);
    RUN_TEST(test_not_idle_while_events_wait_in_the_fifo);
    RUN_TEST(test_nothing_happens_when_nobody_touches_it);
    RUN_TEST(test_7_ms_bounce_burst_gives_one_press_stamped_at_first_contact);
    RUN_TEST(test_noise_glitch_gives_nothing_and_leaves_no_stale_stamp);
    RUN_TEST(test_clean_press_is_reported_exactly_8_ms_after_contact);
    RUN_TEST(test_20_clean_ack_presses_give_20_ack_press);
    RUN_TEST(test_mode_short_comes_after_the_double_press_window);
    RUN_TEST(test_20_single_mode_presses_give_20_press_and_20_short);
    RUN_TEST(test_double_press_gives_press_press_double_and_no_short);
    RUN_TEST(test_10_double_presses_give_10_double_and_0_short);
    RUN_TEST(test_two_presses_400_ms_apart_give_two_shorts);
    RUN_TEST(test_mode_held_2500_ms_gives_one_long_and_no_short);
    RUN_TEST(test_long_is_cancelled_by_ack);
    RUN_TEST(test_chord_4_s_gives_hang);
    RUN_TEST(test_chord_7_s_gives_crash);
    RUN_TEST(test_chord_released_at_2_s_gives_nothing);
    RUN_TEST(test_chord_is_decided_when_the_first_button_is_released);
    RUN_TEST(test_both_pressed_in_the_same_ms_both_get_delivered);
    RUN_TEST(test_chord_held_ms_counts_while_both_are_down);
    RUN_TEST(test_works_across_the_32_bit_ms_wrap);
}
