#include "blackbox.h"

/* Bytes covered by the CRC: everything in front of the crc field (offsets 0..527). */
#define BB_CRC_LEN offsetof(blackbox_store_t, crc)

uint16_t blackbox_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0; i < len; i++) {
        /* Bring the next byte into the top 8 bits of the register. */
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int bit = 0; bit < 8; bit++) {
            /* Shift one bit out at the top. If it was a 1, "subtract" the polynomial (XOR). */
            if ((crc & 0x8000U) != 0U) {
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

static uint16_t store_crc(const blackbox_store_t *s)
{
    /* Reading any object through an unsigned char pointer is allowed in C (no aliasing problem). */
    return blackbox_crc16((const uint8_t *)s, BB_CRC_LEN);
}

static void seal(blackbox_store_t *s)
{
    s->crc = store_crc(s);
}

/* Slot of record i (0 = oldest). The oldest sits `count` slots behind head, wrapping around. */
static uint16_t slot_of(const blackbox_store_t *s, uint16_t i)
{
    return (uint16_t)((s->head + BLACKBOX_CAPACITY - s->count + i) % BLACKBOX_CAPACITY);
}

static bb_why_t check(const blackbox_store_t *s)
{
    if (s->magic != BLACKBOX_MAGIC) {
        return BB_WHY_MAGIC;
    }
    if (s->crc != store_crc(s)) {
        return BB_WHY_CRC;
    }
    /* Only reached with a correct CRC, i.e. a firmware that wrote bad indices and sealed them.
     * Still checked: slot_of() and blackbox_add() would index out of the array otherwise. */
    if (s->head >= BLACKBOX_CAPACITY || s->count > BLACKBOX_CAPACITY) {
        return BB_WHY_INDEX;
    }
    return BB_WHY_NONE;
}

bb_open_result_t blackbox_open(blackbox_t *bb, void *buf, size_t len, bb_why_t *why)
{
    bb_why_t reason;
    bb_open_result_t result;

    if (bb == NULL) {
        return BB_FRESH;
    }
    bb->store = NULL;
    if (buf == NULL || len < sizeof(blackbox_store_t) || ((uintptr_t)buf % _Alignof(blackbox_store_t)) != 0U) {
        /* Nothing is written; every later call sees store == NULL and does nothing. */
        reason = BB_WHY_SIZE;
        result = BB_FRESH;
    } else {
        blackbox_store_t *s = (blackbox_store_t *)buf;
        reason = check(s);
        if (reason == BB_WHY_NONE) {
            s->boot++;
            result = BB_RESTORED;
        } else {
            /* Wipe every byte so nothing from the noise survives. A struct assignment from an all-zero
             * compound literal sets every member; the store has no hidden padding (_Static_assert in
             * blackbox.h, pad is a named field), so that is every byte. */
            *s = (blackbox_store_t){0};
            s->magic = BLACKBOX_MAGIC;
            s->boot = 1U;
            result = BB_FRESH;
        }
        seal(s);
        bb->store = s;
    }
    if (why != NULL) {
        *why = reason;
    }
    return result;
}

void blackbox_add(blackbox_t *bb, bb_type_t type, uint8_t arg, uint16_t aux, uint32_t t_ms)
{
    if (bb == NULL || bb->store == NULL) {
        return;
    }
    blackbox_store_t *s = bb->store;
    s->rec[s->head] = (bb_record_t){.t_ms = t_ms, .type = (uint8_t)type, .arg = arg, .aux = aux};
    s->head = (uint16_t)((s->head + 1U) % BLACKBOX_CAPACITY);
    if (s->count < BLACKBOX_CAPACITY) {
        s->count++;
    }
    seal(s);
}

uint16_t blackbox_count(const blackbox_t *bb)
{
    return (bb == NULL || bb->store == NULL) ? 0U : bb->store->count;
}

bool blackbox_get(const blackbox_t *bb, uint16_t i, bb_record_t *out)
{
    if (bb == NULL || bb->store == NULL || out == NULL || i >= bb->store->count) {
        return false;
    }
    *out = bb->store->rec[slot_of(bb->store, i)];
    return true;
}

uint32_t blackbox_boot(const blackbox_t *bb)
{
    return (bb == NULL || bb->store == NULL) ? 0U : bb->store->boot;
}

uint32_t blackbox_sleep_cycles(const blackbox_t *bb)
{
    return (bb == NULL || bb->store == NULL) ? 0U : bb->store->sleep_cycles;
}

void blackbox_sleep_cycle_inc(blackbox_t *bb)
{
    if (bb == NULL || bb->store == NULL) {
        return;
    }
    bb->store->sleep_cycles++;
    seal(bb->store);
}

uint16_t blackbox_dump_part(const blackbox_t *bb, uint16_t first, uint16_t max, bb_visit_fn fn, void *ctx)
{
    if (bb == NULL || bb->store == NULL || fn == NULL) {
        return first;
    }
    const blackbox_store_t *s = bb->store;

    /* Records carry no boot number (8 bytes, ADR-002). Count the RESET records in the ring: the
     * newest one starts the current boot, so the records before the oldest RESET belong to
     * boot - resets. Each RESET seen on the way then moves one boot forward. */
    uint32_t resets = 0;
    for (uint16_t i = 0; i < s->count; i++) {
        if (s->rec[slot_of(s, i)].type == (uint8_t)BB_EV_RESET) {
            resets++;
        }
    }
    uint32_t boot = (resets <= s->boot) ? (s->boot - resets) : 0U;
    uint16_t i = 0;
    /* Walk from the oldest every time, also for a later part: only that gives the boot number of
     * record `first`. 64 steps of a compare, cheap next to one printed line. */
    for (; i < s->count && (i < first || i - first < max); i++) {
        const bb_record_t *r = &s->rec[slot_of(s, i)];
        if (r->type == (uint8_t)BB_EV_RESET) {
            boot++;
        }
        if (i >= first) {
            fn(ctx, i, boot, r);
        }
    }
    return (i > first) ? i : first;
}

void blackbox_dump(const blackbox_t *bb, bb_visit_fn fn, void *ctx)
{
    (void)blackbox_dump_part(bb, 0U, BLACKBOX_CAPACITY, fn, ctx);
}

const char *blackbox_type_name(uint8_t type)
{
    /* Designated initializers: each name sits at its enum value; gaps read as NULL. */
    static const char *const NAMES[] = {
        [BB_EV_RESET] = "RESET",         [BB_EV_STATE] = "STATE", [BB_EV_BUTTON] = "BUTTON", [BB_EV_LEVEL] = "LEVEL",
        [BB_EV_I2C_FAULT] = "I2C_FAULT", [BB_EV_SLEEP] = "SLEEP", [BB_EV_WAKE] = "WAKE",
    };
    if (type >= sizeof(NAMES) / sizeof(NAMES[0]) || NAMES[type] == NULL) {
        return "?";
    }
    return NAMES[type];
}

const char *blackbox_why_name(bb_why_t why)
{
    switch (why) {
    case BB_WHY_NONE:
        return "none";
    case BB_WHY_SIZE:
        return "size";
    case BB_WHY_MAGIC:
        return "magic";
    case BB_WHY_CRC:
        return "crc";
    case BB_WHY_INDEX:
        return "index";
    default:
        return "?";
    }
}
