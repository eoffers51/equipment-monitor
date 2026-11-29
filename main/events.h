#pragma once

/*
 * events: what the other tasks send to the control task (ADR-006: main/events.h).
 * T08: the analysis window. T10: button events from the tick ISR. T13 adds the faults.
 * Plain data only: an event is copied into the queue, so it must not point at anything.
 */

#include <stdint.h>

#include "analysis.h"
#include "button_decoder.h"

typedef enum {
    EVT_WINDOW = 0, /* one 50 ms analysis window from the sampler (T08) */
    EVT_BUTTON,     /* one decoded button event from the 1 kHz tick ISR (T10) */
} app_evt_type_t;

/* A button event with the two µs timestamps the §9 latency needs. */
typedef struct {
    btn_event_t ev;
    int64_t t_edge_us; /* first raw contact (*_PRESS only, else 0) */
    int64_t t_isr_us;  /* the tick that emitted the event */
} app_btn_evt_t;

typedef struct {
    app_evt_type_t type;
    union {
        analysis_result_t window; /* EVT_WINDOW */
        app_btn_evt_t button;     /* EVT_BUTTON */
    };
} app_evt_t;
