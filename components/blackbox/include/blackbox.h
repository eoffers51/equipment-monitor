#pragma once

/* blackbox: the last 64 timestamped events, kept in memory that survives resets (TASK.md §6, ADR-002).
 * Hardware-free plain C11 (ADR-006): it works on a byte buffer the caller hands to blackbox_open().
 * On the chip that buffer is the RTC_NOINIT_ATTR area from hal_rtcmem; on the PC it is a test array.
 * No malloc, no locks: there must be exactly one writer (the control task, plus app_main at boot
 * before any task runs). Every blackbox_add() rewrites the CRC, so the store is consistent after each add. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BLACKBOX_CAPACITY 64U
/* "BLK1" in ASCII. Any fixed value works; a readable one is easy to spot in a memory dump. */
#define BLACKBOX_MAGIC 0x424C4B31UL

/* Event types. 0 is not a type on purpose: a zeroed record never looks like a real event. */
typedef enum {
    BB_EV_RESET = 1,     /* arg = esp_reset_reason_t code, aux = culprit id (T14, 0 = none) */
    BB_EV_STATE = 2,     /* arg = new fsm_state_t, aux = old fsm_state_t */
    BB_EV_BUTTON = 3,    /* arg = button event code, aux = 0 */
    BB_EV_LEVEL = 4,     /* arg = signal (0 vibration, 1 temperature), aux = new level */
    BB_EV_I2C_FAULT = 5, /* sensor / I2C fault: arg = the caller's fault kind (0 = read errors), aux = error count */
    BB_EV_SLEEP = 6,     /* T16: arg = 0, aux = sleep cycles (low 16 bits) */
    BB_EV_WAKE = 7, /* T16: arg = EXT1 pin mask (bit n = GPIOn, buttons 4/5 → 0x10/0x20/0x30), aux = sleep cycles */
} bb_type_t;

/* One event, 8 bytes (ADR-002). Field order puts the uint32_t first, so there is no padding. */
typedef struct {
    uint32_t t_ms; /* ms since this boot */
    uint8_t type;  /* bb_type_t, stored as one byte */
    uint8_t arg;
    uint16_t aux;
} bb_record_t;

/* The whole store, exactly what lives in RTC RAM. The CRC covers every byte before it
 * (offsetof(blackbox_store_t, crc)). All fields are listed explicitly, including the padding,
 * so no byte of the struct is "hidden" and every byte has a known value after a FRESH start. */
typedef struct {
    uint32_t magic;        /* BLACKBOX_MAGIC when the store has been initialised */
    uint32_t boot;         /* boots since the last FRESH start; 1 = the boot that created it */
    uint32_t sleep_cycles; /* §8: deep-sleep cycles, kept across sleeps (T16) */
    uint16_t head;         /* next slot to write, 0..BLACKBOX_CAPACITY-1 */
    uint16_t count;        /* valid records, 0..BLACKBOX_CAPACITY */
    bb_record_t rec[BLACKBOX_CAPACITY];
    uint16_t crc; /* CRC-16/CCITT-FALSE over all bytes before this field */
    uint16_t pad; /* explicit tail padding (struct size must be a multiple of 4); always 0, not in the CRC */
} blackbox_store_t;

_Static_assert(sizeof(bb_record_t) == 8, "ADR-002: a record is 8 bytes");
_Static_assert(sizeof(blackbox_store_t) == 16 + BLACKBOX_CAPACITY * 8 + 4, "no hidden padding in the store");
_Static_assert(sizeof(blackbox_store_t) <= 600, "T13: the RTC struct must stay <= 600 bytes");

typedef enum {
    BB_RESTORED = 0, /* old log kept */
    BB_FRESH = 1,    /* store wiped and initialised; see bb_why_t */
} bb_open_result_t;

/* Why blackbox_open() started fresh. The checks run in this order; the first failure wins. */
typedef enum {
    BB_WHY_NONE = 0,  /* RESTORED */
    BB_WHY_SIZE = 1,  /* buffer too small or NULL: nothing is written */
    BB_WHY_MAGIC = 2, /* magic word wrong: never initialised, or power was lost */
    BB_WHY_CRC = 3,   /* magic right, CRC wrong: some byte changed */
    BB_WHY_INDEX = 4, /* CRC right but head/count out of range */
} bb_why_t;

/* The handle. It only points at the caller's buffer; the buffer owns all state, so a reset
 * loses nothing but this pointer, which blackbox_open() sets again. */
typedef struct {
    blackbox_store_t *store;
} blackbox_t;

/* Called once per record by blackbox_dump(), oldest first. i = 0 for the oldest record.
 * boot = the boot that record belongs to (derived from the RESET records, see blackbox_dump()). */
typedef void (*bb_visit_fn)(void *ctx, uint16_t i, uint32_t boot, const bb_record_t *rec);

/* Validate buf (magic, CRC, indices, in that order). Valid: keep it, boot += 1, RESTORED.
 * Invalid: zero it, magic set, boot = 1, sleep_cycles = 0, FRESH. *why (may be NULL) gets the reason.
 * buf must be 4-byte aligned and at least sizeof(blackbox_store_t) long. Does NOT add the RESET
 * record: the caller adds it next, so the first entry of every boot is the reset reason (§6). */
bb_open_result_t blackbox_open(blackbox_t *bb, void *buf, size_t len, bb_why_t *why);

/* Append one record; when full, the oldest is overwritten. Rewrites the CRC. */
void blackbox_add(blackbox_t *bb, bb_type_t type, uint8_t arg, uint16_t aux, uint32_t t_ms);

/* Number of valid records, 0..BLACKBOX_CAPACITY. */
uint16_t blackbox_count(const blackbox_t *bb);

/* Record i, 0 = oldest. Returns false (and leaves *out alone) if i >= count. */
bool blackbox_get(const blackbox_t *bb, uint16_t i, bb_record_t *out);

/* Current boot number (1 after a FRESH start). */
uint32_t blackbox_boot(const blackbox_t *bb);

/* §8 sleep-cycle counter: read, and add one (rewrites the CRC). Used from T16. */
uint32_t blackbox_sleep_cycles(const blackbox_t *bb);
void blackbox_sleep_cycle_inc(blackbox_t *bb);

/* Visit every record oldest first. The caller formats and prints (this component has no printf
 * target), e.g. "#<i> boot=<b> t=<ms> <TYPE> <arg> <aux>" in main/. */
void blackbox_dump(const blackbox_t *bb, bb_visit_fn fn, void *ctx);

/* The same, for at most `max` records starting at record `first` (0 = oldest), so a slow printer can
 * spread a dump over several calls. The boot numbers are the same as in a full dump. Returns the
 * index after the last record visited; the dump is complete when that equals blackbox_count().
 * Between calls the log must not change, or the indices shift: dump from a copy of the store. */
uint16_t blackbox_dump_part(const blackbox_t *bb, uint16_t first, uint16_t max, bb_visit_fn fn, void *ctx);

/* Short names for log lines: "RESET", "STATE", ... / "size", "magic", ... ("?" if unknown). */
const char *blackbox_type_name(uint8_t type);
const char *blackbox_why_name(bb_why_t why);

/* CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no final XOR). Hand-written loop,
 * not esp_rom_crc, so it builds on the PC. Check value: "123456789" -> 0x29B1. Public for that test. */
uint16_t blackbox_crc16(const uint8_t *data, size_t len);
