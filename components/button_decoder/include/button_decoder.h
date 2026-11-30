#pragma once

/* button_decoder: two raw button levels sampled every 1 ms → debounced, classified events
 * (TASKS.md T10, §4, §7; ADR-005 and its 2026-11-29 amendment). Hardware-free plain C11 (ADR-006):
 * it is fed booleans and a millisecond clock, so the host tests drive it tick by tick.
 * The caller owns the state (no malloc). Call button_decoder_feed() exactly once per tick. */

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BTN_NONE = 0,
    BTN_ACK_PRESS,   /* ACK debounced press edge: acknowledge */
    BTN_MODE_PRESS,  /* MODE debounced press edge: feedback + latency only */
    BTN_MODE_SHORT,  /* released before long_ms, no second press within double_ms */
    BTN_MODE_DOUBLE, /* second press edge within double_ms of the first release */
    BTN_MODE_LONG,   /* held long_ms with ACK up and no chord, once per press */
    BTN_CHORD_HANG,  /* both held >= hang_ms and < crash_ms, on the first release */
    BTN_CHORD_CRASH, /* both held >= crash_ms, on the first release */
} btn_event_type_t;

typedef struct {
    btn_event_type_t type;
    uint32_t t_edge_ms; /* *_PRESS only: the first raw contact of this press (before debouncing) */
} btn_event_t;

typedef struct {
    uint8_t debounce_samples; /* identical samples for a level change (8) */
    uint32_t double_ms;       /* 300 */
    uint32_t long_ms;         /* 2000 */
    uint32_t hang_ms;         /* 3000 */
    uint32_t crash_ms;        /* 6000 */
} button_decoder_cfg_t;

/* One button line: debounced level plus the raw-edge timestamp (ADR-005 amendment: quiet rule). */
typedef struct {
    bool stable;         /* debounced: true = pressed */
    uint8_t diff_count;  /* raw samples in a row that differ from `stable` */
    uint8_t quiet_count; /* raw samples in a row equal to `stable` (saturates at debounce_samples) */
    uint32_t t_edge_ms;  /* first raw change after >= debounce_samples ms of quiet */
} btn_line_t;

typedef enum {
    MODE_ST_IDLE = 0,
    MODE_ST_HELD,
    MODE_ST_WAIT_SECOND,
    MODE_ST_HELD_DOUBLE,
} mode_state_t;

#define BUTTON_DECODER_FIFO_LEN 4U

typedef struct {
    button_decoder_cfg_t cfg;
    btn_line_t ack;
    btn_line_t mode;
    mode_state_t mode_state;
    uint32_t t_mode_press_ms;
    uint32_t t_mode_release_ms;
    bool long_sent;     /* MODE_LONG already given for this press */
    bool mode_in_chord; /* this MODE press was part of a chord: no SHORT / LONG from it */
    bool chord_active;
    bool chord_consumed; /* T16: this chord was already held at start (the deep-sleep wake): no event */
    uint32_t t_chord_start_ms;
    uint32_t chord_held_ms; /* 0 unless both are held; one aligned 32-bit word, written once per feed */
    btn_event_t fifo[BUTTON_DECODER_FIFO_LEN];
    uint8_t fifo_head;
    uint8_t fifo_count;
    uint32_t overflows; /* events that did not fit the FIFO (should stay 0) */
} button_decoder_t;

/* Both buttons released and quiet. Returns false if a timing is 0 or out of order
 * (debounce_samples 1..255, long_ms < hang_ms < crash_ms). */
bool button_decoder_init(button_decoder_t *d, const button_decoder_cfg_t *cfg);

/* T16: call once after init, before the first feed, with the raw levels at boot. A button that is
 * already down (the press that woke the chip from deep sleep) starts as "held and consumed": its
 * release gives no event, not even a chord. Only its NEXT press counts (docs/fsm.md). */
void button_decoder_start_held(button_decoder_t *d, bool ack_down, bool mode_down);

/* One 1 ms tick. `*_down` = pressed (the caller maps the pin level). Returns at most one event;
 * BTN_NONE if nothing is due. now_ms may wrap (all comparisons are unsigned differences). */
btn_event_t button_decoder_feed(button_decoder_t *d, bool ack_down, bool mode_down, uint32_t now_ms);

/* True when the decoder has nothing in progress (T15): both lines released, debounced AND quiet
 * (no raw change for debounce_samples ticks), no MODE press waiting for its double-press window,
 * no chord, no event still in the FIFO. Only then may the caller stop feeding it for a while (light
 * sleep pauses the tick): with anything in progress, a pause would stretch its timing. */
bool button_decoder_idle(const button_decoder_t *d);

/* How long both buttons have been held, ms; 0 when they are not both down. */
uint32_t button_decoder_chord_held_ms(const button_decoder_t *d);

/* "ACK_PRESS", "MODE_PRESS", ... for log lines. */
const char *button_decoder_event_name(btn_event_type_t type);
