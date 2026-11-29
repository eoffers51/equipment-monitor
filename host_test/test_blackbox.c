#include <stdint.h>
#include <string.h>
#include "unity.h"
#include "blackbox.h"

/*
 * Tests for blackbox (TASKS.md T13 step 2). The "RTC RAM" is a plain static array here: a test
 * fills it with what the chip would find after power-up, a crash or a corruption, and checks
 * what blackbox_open() decides. uint32_t elements make the array 4-byte aligned like the RTC buffer.
 */

static uint32_t s_mem[(sizeof(blackbox_store_t) + 3U) / 4U];

static blackbox_store_t *store(void)
{
    return (blackbox_store_t *)s_mem;
}

/* A fresh store with records t_ms = 1..n (type STATE, arg = low byte of i). */
static blackbox_t fresh_with(uint32_t n)
{
    blackbox_t bb;
    memset(s_mem, 0, sizeof(s_mem));
    blackbox_open(&bb, s_mem, sizeof(s_mem), NULL);
    for (uint32_t i = 1; i <= n; i++) {
        blackbox_add(&bb, BB_EV_STATE, (uint8_t)i, 0, i);
    }
    return bb;
}

/* What the firmware would do after a reset: open the same memory again. */
static bb_open_result_t reopen(blackbox_t *bb, bb_why_t *why)
{
    return blackbox_open(bb, s_mem, sizeof(s_mem), why);
}

/* The published check value of CRC-16/CCITT-FALSE. If this fails, every other CRC is wrong too. */
static void test_crc16_check_value(void)
{
    const uint8_t text[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    TEST_ASSERT_EQUAL_HEX16(0x29B1, blackbox_crc16(text, sizeof(text)));
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, blackbox_crc16(text, 0)); /* no bytes: the start value */
}

/* Zeroed memory (magic 0): FRESH (magic), boot 1, empty, and every byte after the header is 0. */
static void test_open_on_zeroed_memory_is_fresh(void)
{
    blackbox_t bb;
    bb_why_t why = BB_WHY_NONE;
    memset(s_mem, 0, sizeof(s_mem));
    TEST_ASSERT_EQUAL(BB_FRESH, blackbox_open(&bb, s_mem, sizeof(s_mem), &why));
    TEST_ASSERT_EQUAL(BB_WHY_MAGIC, why);
    TEST_ASSERT_EQUAL_HEX32(BLACKBOX_MAGIC, store()->magic);
    TEST_ASSERT_EQUAL_UINT32(1, blackbox_boot(&bb));
    TEST_ASSERT_EQUAL_UINT16(0, blackbox_count(&bb));
}

/* "Power-up noise": every byte random-looking. Wiped to a clean store, no garbage left. */
static void test_open_on_noise_wipes_everything(void)
{
    blackbox_t bb;
    bb_why_t why = BB_WHY_NONE;
    uint8_t *p = (uint8_t *)s_mem;
    uint32_t x = 12345U;
    for (size_t i = 0; i < sizeof(s_mem); i++) {
        x = x * 1103515245U + 12345U; /* simple LCG, fixed seed: the same "noise" every run */
        p[i] = (uint8_t)(x >> 16);
    }
    TEST_ASSERT_EQUAL(BB_FRESH, reopen(&bb, &why));
    TEST_ASSERT_EQUAL(BB_WHY_MAGIC, why);
    TEST_ASSERT_EQUAL_UINT16(0, store()->head);
    TEST_ASSERT_EQUAL_UINT16(0, store()->pad);
    for (uint16_t i = 0; i < BLACKBOX_CAPACITY; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, store()->rec[i].type);
        TEST_ASSERT_EQUAL_UINT32(0, store()->rec[i].t_ms);
    }
}

/* 70 adds: the newest 64 stay, oldest first (t = 7..70), count stops at 64. */
static void test_70_adds_keep_the_newest_64_in_order(void)
{
    blackbox_t bb = fresh_with(70);
    bb_record_t r;
    TEST_ASSERT_EQUAL_UINT16(64, blackbox_count(&bb));
    for (uint16_t i = 0; i < 64; i++) {
        TEST_ASSERT_TRUE(blackbox_get(&bb, i, &r));
        TEST_ASSERT_EQUAL_UINT32(7U + i, r.t_ms);
    }
    TEST_ASSERT_FALSE(blackbox_get(&bb, 64, &r));
}

/* Fewer than 64, and exactly 64: the ring edges. */
static void test_ring_edges_3_and_64(void)
{
    blackbox_t bb = fresh_with(3);
    bb_record_t r;
    TEST_ASSERT_EQUAL_UINT16(3, blackbox_count(&bb));
    TEST_ASSERT_TRUE(blackbox_get(&bb, 0, &r));
    TEST_ASSERT_EQUAL_UINT32(1, r.t_ms);
    TEST_ASSERT_TRUE(blackbox_get(&bb, 2, &r));
    TEST_ASSERT_EQUAL_UINT32(3, r.t_ms);
    TEST_ASSERT_FALSE(blackbox_get(&bb, 3, &r));

    bb = fresh_with(64);
    TEST_ASSERT_EQUAL_UINT16(64, blackbox_count(&bb));
    TEST_ASSERT_EQUAL_UINT16(0, store()->head); /* wrapped exactly once */
    TEST_ASSERT_TRUE(blackbox_get(&bb, 0, &r));
    TEST_ASSERT_EQUAL_UINT32(1, r.t_ms);
    TEST_ASSERT_TRUE(blackbox_get(&bb, 63, &r));
    TEST_ASSERT_EQUAL_UINT32(64, r.t_ms);
}

/* A reset with intact memory: RESTORED, boot + 1, all records still there. */
static void test_reopen_valid_store_is_restored(void)
{
    blackbox_t bb = fresh_with(10);
    bb_why_t why = BB_WHY_MAGIC;
    bb_record_t r;
    TEST_ASSERT_EQUAL(BB_RESTORED, reopen(&bb, &why));
    TEST_ASSERT_EQUAL(BB_WHY_NONE, why);
    TEST_ASSERT_EQUAL_UINT32(2, blackbox_boot(&bb));
    TEST_ASSERT_EQUAL_UINT16(10, blackbox_count(&bb));
    TEST_ASSERT_TRUE(blackbox_get(&bb, 9, &r));
    TEST_ASSERT_EQUAL_UINT32(10, r.t_ms);
    /* The boot++ was sealed: a second reset is RESTORED again. */
    TEST_ASSERT_EQUAL(BB_RESTORED, reopen(&bb, &why));
    TEST_ASSERT_EQUAL_UINT32(3, blackbox_boot(&bb));
}

/* One flipped bit anywhere under the CRC (header, record, last byte before crc): FRESH (crc). */
static void test_one_flipped_byte_is_fresh_crc(void)
{
    const size_t offsets[] = {4, 13, 16 + 5 * 8 + 4, offsetof(blackbox_store_t, crc) - 1U};
    for (size_t k = 0; k < sizeof(offsets) / sizeof(offsets[0]); k++) {
        blackbox_t bb = fresh_with(20);
        bb_why_t why = BB_WHY_NONE;
        ((uint8_t *)s_mem)[offsets[k]] ^= 0x01U;
        TEST_ASSERT_EQUAL(BB_FRESH, reopen(&bb, &why));
        TEST_ASSERT_EQUAL(BB_WHY_CRC, why);
        TEST_ASSERT_EQUAL_UINT16(0, blackbox_count(&bb));
    }
}

/* head = 200: with the CRC left alone the CRC check catches it first; with the CRC recomputed
 * (a firmware bug that sealed bad indices) the index check does. Same for count = 65. */
static void test_head_200_is_fresh_index(void)
{
    blackbox_t bb = fresh_with(5);
    bb_why_t why = BB_WHY_NONE;
    store()->head = 200;
    TEST_ASSERT_EQUAL(BB_FRESH, reopen(&bb, &why));
    TEST_ASSERT_EQUAL(BB_WHY_CRC, why);

    bb = fresh_with(5);
    store()->head = 200;
    store()->crc = blackbox_crc16((const uint8_t *)s_mem, offsetof(blackbox_store_t, crc));
    TEST_ASSERT_EQUAL(BB_FRESH, reopen(&bb, &why));
    TEST_ASSERT_EQUAL(BB_WHY_INDEX, why);

    bb = fresh_with(5);
    store()->count = 65;
    store()->crc = blackbox_crc16((const uint8_t *)s_mem, offsetof(blackbox_store_t, crc));
    TEST_ASSERT_EQUAL(BB_FRESH, reopen(&bb, &why));
    TEST_ASSERT_EQUAL(BB_WHY_INDEX, why);
}

/* §8: the sleep-cycle counter survives open/add cycles and is under the CRC. */
static void test_sleep_counter_survives_open_add_cycles(void)
{
    blackbox_t bb = fresh_with(0);
    for (uint32_t cycle = 1; cycle <= 5; cycle++) {
        blackbox_sleep_cycle_inc(&bb);
        blackbox_add(&bb, BB_EV_SLEEP, 0, (uint16_t)cycle, 100U * cycle);
        TEST_ASSERT_EQUAL(BB_RESTORED, reopen(&bb, NULL));
        blackbox_add(&bb, BB_EV_RESET, 8, 0, 0);
        TEST_ASSERT_EQUAL_UINT32(cycle, blackbox_sleep_cycles(&bb));
    }
    /* and it is covered by the CRC: changing it without sealing is detected */
    store()->sleep_cycles = 99;
    bb_why_t why = BB_WHY_NONE;
    TEST_ASSERT_EQUAL(BB_FRESH, reopen(&bb, &why));
    TEST_ASSERT_EQUAL(BB_WHY_CRC, why);
    TEST_ASSERT_EQUAL_UINT32(0, blackbox_sleep_cycles(&bb));
}

/* Too small, NULL or misaligned buffer: FRESH (size), nothing written, later calls do nothing. */
static void test_bad_buffer_is_refused(void)
{
    blackbox_t bb;
    bb_why_t why = BB_WHY_NONE;
    memset(s_mem, 0xAB, sizeof(s_mem));
    TEST_ASSERT_EQUAL(BB_FRESH, blackbox_open(&bb, s_mem, sizeof(blackbox_store_t) - 1U, &why));
    TEST_ASSERT_EQUAL(BB_WHY_SIZE, why);
    blackbox_add(&bb, BB_EV_STATE, 1, 2, 3);
    TEST_ASSERT_EQUAL_UINT16(0, blackbox_count(&bb));
    TEST_ASSERT_EQUAL_HEX8(0xAB, ((uint8_t *)s_mem)[0]); /* untouched */

    TEST_ASSERT_EQUAL(BB_FRESH, blackbox_open(&bb, NULL, sizeof(s_mem), &why));
    TEST_ASSERT_EQUAL(BB_WHY_SIZE, why);
    /* long enough but not 4-byte aligned: refused too (a u32 load from an odd address can fault) */
    static uint32_t big[sizeof(s_mem) / 4U + 4U];
    TEST_ASSERT_EQUAL(BB_FRESH, blackbox_open(&bb, (uint8_t *)big + 1, sizeof(big) - 1U, &why));
    TEST_ASSERT_EQUAL(BB_WHY_SIZE, why);
}

/* dump: oldest first, with the boot number worked out from the RESET records. */
typedef struct {
    uint16_t n;
    uint32_t boot[8];
    uint32_t t[8];
} visits_t;

static void visit(void *ctx, uint16_t i, uint32_t boot, const bb_record_t *rec)
{
    visits_t *v = (visits_t *)ctx;
    TEST_ASSERT_EQUAL_UINT16(v->n, i);
    if (v->n < 8U) {
        v->boot[v->n] = boot;
        v->t[v->n] = rec->t_ms;
    }
    v->n++;
}

static void test_dump_gives_boot_numbers_across_resets(void)
{
    /* boot 1: RESET, two events; reset; boot 2: RESET, one event */
    blackbox_t bb = fresh_with(0);
    blackbox_add(&bb, BB_EV_RESET, 1, 0, 0);
    blackbox_add(&bb, BB_EV_BUTTON, 2, 0, 500);
    blackbox_add(&bb, BB_EV_STATE, 3, 1, 600);
    reopen(&bb, NULL);
    blackbox_add(&bb, BB_EV_RESET, 1, 0, 0);
    blackbox_add(&bb, BB_EV_BUTTON, 2, 0, 900);

    visits_t v = {0};
    blackbox_dump(&bb, visit, &v);
    TEST_ASSERT_EQUAL_UINT16(5, v.n);
    const uint32_t boot[] = {1, 1, 1, 2, 2};
    const uint32_t t[] = {0, 500, 600, 0, 900};
    TEST_ASSERT_EQUAL_UINT32_ARRAY(boot, v.boot, 5);
    TEST_ASSERT_EQUAL_UINT32_ARRAY(t, v.t, 5);
}

/* After the ring wrapped, the oldest records come from a boot whose RESET was overwritten. */
static void test_dump_boot_number_after_the_reset_record_was_overwritten(void)
{
    blackbox_t bb = fresh_with(70); /* boot 1, no RESET left: 64 STATE records */
    reopen(&bb, NULL);              /* boot 2 */
    blackbox_add(&bb, BB_EV_RESET, 3, 0, 0);
    visits_t v = {0};
    blackbox_dump(&bb, visit, &v);
    TEST_ASSERT_EQUAL_UINT16(64, v.n);
    TEST_ASSERT_EQUAL_UINT32(1, v.boot[0]); /* t = 8: still boot 1 */
    TEST_ASSERT_EQUAL_UINT32(8, v.t[0]);
}

/* A dump in parts of 8 visits the same records with the same boot numbers as a full dump. */
typedef struct {
    uint16_t n;
    uint32_t boot[BLACKBOX_CAPACITY];
    uint32_t t[BLACKBOX_CAPACITY];
} all_visits_t;

static void visit_all(void *ctx, uint16_t i, uint32_t boot, const bb_record_t *rec)
{
    all_visits_t *v = (all_visits_t *)ctx;
    TEST_ASSERT_EQUAL_UINT16(v->n, i); /* no gap, no repeat between parts */
    v->boot[i] = boot;
    v->t[i] = rec->t_ms;
    v->n++;
}

static void test_dump_in_parts_equals_full_dump(void)
{
    /* 70 records over 3 boots, so the ring is full and the oldest RESET is overwritten */
    blackbox_t bb = fresh_with(0);
    for (uint32_t k = 1; k <= 70; k++) {
        if (k == 30 || k == 50) {
            reopen(&bb, NULL);
            blackbox_add(&bb, BB_EV_RESET, 3, 0, k);
        } else {
            blackbox_add(&bb, BB_EV_STATE, 0, 0, k);
        }
    }
    all_visits_t full = {0};
    blackbox_dump(&bb, visit_all, &full);

    all_visits_t parts = {0};
    uint16_t next = 0;
    int calls = 0;
    while (next < blackbox_count(&bb)) {
        next = blackbox_dump_part(&bb, next, 8, visit_all, &parts);
        calls++;
    }
    TEST_ASSERT_EQUAL_INT(8, calls); /* 64 / 8 */
    TEST_ASSERT_EQUAL_UINT16(64, parts.n);
    TEST_ASSERT_EQUAL_UINT32_ARRAY(full.boot, parts.boot, 64);
    TEST_ASSERT_EQUAL_UINT32_ARRAY(full.t, parts.t, 64);
    TEST_ASSERT_EQUAL_UINT32(1, parts.boot[0]);  /* t = 7: boot 1, its RESET is gone */
    TEST_ASSERT_EQUAL_UINT32(3, parts.boot[63]); /* t = 70: after the second RESET */
    /* past the end: nothing visited, index unchanged */
    TEST_ASSERT_EQUAL_UINT16(64, blackbox_dump_part(&bb, 64, 8, visit_all, &parts));
    TEST_ASSERT_EQUAL_UINT16(64, parts.n);
}

static void test_names(void)
{
    TEST_ASSERT_EQUAL_STRING("RESET", blackbox_type_name(BB_EV_RESET));
    TEST_ASSERT_EQUAL_STRING("WAKE", blackbox_type_name(BB_EV_WAKE));
    TEST_ASSERT_EQUAL_STRING("?", blackbox_type_name(0));
    TEST_ASSERT_EQUAL_STRING("?", blackbox_type_name(200));
    TEST_ASSERT_EQUAL_STRING("crc", blackbox_why_name(BB_WHY_CRC));
    TEST_ASSERT_EQUAL_STRING("magic", blackbox_why_name(BB_WHY_MAGIC));
}

void run_blackbox_tests(void)
{
    UnitySetTestFile(__FILE__); // so failures point at this file
    RUN_TEST(test_crc16_check_value);
    RUN_TEST(test_open_on_zeroed_memory_is_fresh);
    RUN_TEST(test_open_on_noise_wipes_everything);
    RUN_TEST(test_70_adds_keep_the_newest_64_in_order);
    RUN_TEST(test_ring_edges_3_and_64);
    RUN_TEST(test_reopen_valid_store_is_restored);
    RUN_TEST(test_one_flipped_byte_is_fresh_crc);
    RUN_TEST(test_head_200_is_fresh_index);
    RUN_TEST(test_sleep_counter_survives_open_add_cycles);
    RUN_TEST(test_bad_buffer_is_refused);
    RUN_TEST(test_dump_gives_boot_numbers_across_resets);
    RUN_TEST(test_dump_boot_number_after_the_reset_record_was_overwritten);
    RUN_TEST(test_dump_in_parts_equals_full_dump);
    RUN_TEST(test_names);
}
