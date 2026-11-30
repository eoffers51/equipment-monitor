#include "button_decoder.h"

typedef enum {
    EDGE_NONE = 0,
    EDGE_PRESS,
    EDGE_RELEASE,
} line_edge_t;

bool button_decoder_init(button_decoder_t *d, const button_decoder_cfg_t *cfg)
{
    if (cfg->debounce_samples == 0U || cfg->double_ms == 0U || !(cfg->long_ms < cfg->hang_ms) ||
        !(cfg->hang_ms < cfg->crash_ms)) {
        return false;
    }
    *d = (button_decoder_t){.cfg = *cfg};
    /* Start "quiet": the first raw change after boot gets a timestamp. */
    d->ack.quiet_count = cfg->debounce_samples;
    d->mode.quiet_count = cfg->debounce_samples;
    return true;
}

/* Debounce one line: the level flips after debounce_samples raw samples in a row that differ from it.
 * Any sample equal to the level restarts the count, so a bounce burst never gets through half-way. */
static line_edge_t line_step(btn_line_t *l, bool raw, uint32_t now_ms, uint8_t debounce)
{
    if (raw == l->stable) {
        l->diff_count = 0U;
        if (l->quiet_count < debounce) {
            l->quiet_count++;
        }
        return EDGE_NONE;
    }

    /* Quiet rule: only the first change after a quiet line is the "contact" moment. Inside a bounce
     * burst the line was never quiet, so the stamp of the first contact is kept. */
    if (l->quiet_count >= debounce) {
        l->t_edge_ms = now_ms;
    }
    l->quiet_count = 0U;
    l->diff_count++;
    if (l->diff_count < debounce) {
        return EDGE_NONE;
    }
    l->stable = raw;
    l->diff_count = 0U;
    return raw ? EDGE_PRESS : EDGE_RELEASE;
}

static void push(button_decoder_t *d, btn_event_type_t type, uint32_t t_edge_ms)
{
    if (d->fifo_count >= BUTTON_DECODER_FIFO_LEN) {
        d->overflows++;
        return;
    }
    const uint8_t tail = (uint8_t)((d->fifo_head + d->fifo_count) % BUTTON_DECODER_FIFO_LEN);
    d->fifo[tail] = (btn_event_t){.type = type, .t_edge_ms = t_edge_ms};
    d->fifo_count++;
}

static btn_event_t pop(button_decoder_t *d)
{
    if (d->fifo_count == 0U) {
        return (btn_event_t){.type = BTN_NONE};
    }
    const btn_event_t e = d->fifo[d->fifo_head];
    d->fifo_head = (uint8_t)((d->fifo_head + 1U) % BUTTON_DECODER_FIFO_LEN);
    d->fifo_count--;
    return e;
}

static void mode_press(button_decoder_t *d, uint32_t now_ms)
{
    if (d->mode_state == MODE_ST_WAIT_SECOND) {
        if ((now_ms - d->t_mode_release_ms) <= d->cfg.double_ms) {
            push(d, BTN_MODE_PRESS, d->mode.t_edge_ms);
            push(d, BTN_MODE_DOUBLE, 0U);
            d->mode_state = MODE_ST_HELD_DOUBLE;
            return;
        }
        /* The window closed in this very tick: the first press was a short one after all. */
        push(d, BTN_MODE_SHORT, 0U);
    }
    push(d, BTN_MODE_PRESS, d->mode.t_edge_ms);
    d->mode_state = MODE_ST_HELD;
    d->t_mode_press_ms = now_ms;
    d->long_sent = false;
    d->mode_in_chord = false;
}

static void mode_release(button_decoder_t *d, uint32_t now_ms)
{
    if (d->mode_state == MODE_ST_HELD && !d->long_sent && !d->mode_in_chord) {
        d->mode_state = MODE_ST_WAIT_SECOND; /* short or the first half of a double: wait and see */
        d->t_mode_release_ms = now_ms;
    } else {
        d->mode_state = MODE_ST_IDLE; /* after a LONG, a chord or the second press of a double */
    }
}

btn_event_t button_decoder_feed(button_decoder_t *d, bool ack_down, bool mode_down, uint32_t now_ms)
{
    const uint8_t deb = d->cfg.debounce_samples;
    const line_edge_t ack_edge = line_step(&d->ack, ack_down, now_ms, deb);
    const line_edge_t mode_edge = line_step(&d->mode, mode_down, now_ms, deb);

    if (ack_edge == EDGE_PRESS) {
        push(d, BTN_ACK_PRESS, d->ack.t_edge_ms);
    }
    if (mode_edge == EDGE_PRESS) {
        mode_press(d, now_ms);
    }

    /* Chord: from the moment the second button is down until the first is released. */
    const bool both = d->ack.stable && d->mode.stable;
    if (both && !d->chord_active) {
        d->chord_active = true;
        d->t_chord_start_ms = now_ms;
        d->mode_in_chord = true;
    } else if (!both && d->chord_active) {
        const uint32_t held = now_ms - d->t_chord_start_ms;
        if (d->chord_consumed) {
            /* the wake chord: nothing */
        } else if (held >= d->cfg.crash_ms) {
            push(d, BTN_CHORD_CRASH, 0U);
        } else if (held >= d->cfg.hang_ms) {
            push(d, BTN_CHORD_HANG, 0U);
        }
        d->chord_active = false;
        d->chord_consumed = false;
    }
    d->chord_held_ms = (d->chord_active && !d->chord_consumed) ? (now_ms - d->t_chord_start_ms) : 0U;

    if (d->mode_state == MODE_ST_HELD && !d->long_sent && !d->mode_in_chord && !d->ack.stable &&
        (now_ms - d->t_mode_press_ms) >= d->cfg.long_ms) {
        push(d, BTN_MODE_LONG, 0U);
        d->long_sent = true;
    }

    if (mode_edge == EDGE_RELEASE) {
        mode_release(d, now_ms);
    } else if (d->mode_state == MODE_ST_WAIT_SECOND && (now_ms - d->t_mode_release_ms) > d->cfg.double_ms) {
        push(d, BTN_MODE_SHORT, 0U);
        d->mode_state = MODE_ST_IDLE;
    }

    return pop(d);
}

uint32_t button_decoder_chord_held_ms(const button_decoder_t *d)
{
    return d->chord_held_ms;
}

const char *button_decoder_event_name(btn_event_type_t type)
{
    switch (type) {
    case BTN_NONE:
        return "NONE";
    case BTN_ACK_PRESS:
        return "ACK_PRESS";
    case BTN_MODE_PRESS:
        return "MODE_PRESS";
    case BTN_MODE_SHORT:
        return "MODE_SHORT";
    case BTN_MODE_DOUBLE:
        return "MODE_DOUBLE";
    case BTN_MODE_LONG:
        return "MODE_LONG";
    case BTN_CHORD_HANG:
        return "CHORD_HANG";
    case BTN_CHORD_CRASH:
        return "CHORD_CRASH";
    default:
        return "?";
    }
}

void button_decoder_start_held(button_decoder_t *d, bool ack_down, bool mode_down)
{
    /* Debounced "down" from the start, so no PRESS edge ever comes for this press. mode_state stays
     * IDLE: a release in IDLE gives nothing (no SHORT, no LONG, see mode_release()). */
    d->ack.stable = ack_down;
    d->mode.stable = mode_down;
    if (ack_down && mode_down) {
        d->chord_active = true; /* set here, so the first feed does not start a countable chord */
        d->chord_consumed = true;
        d->mode_in_chord = true;
    }
}

static bool line_idle(const btn_line_t *l, uint8_t debounce)
{
    return !l->stable && l->diff_count == 0U && l->quiet_count >= debounce;
}

bool button_decoder_idle(const button_decoder_t *d)
{
    const uint8_t deb = d->cfg.debounce_samples;
    return line_idle(&d->ack, deb) && line_idle(&d->mode, deb) && d->mode_state == MODE_ST_IDLE && !d->chord_active &&
           d->fifo_count == 0U;
}
