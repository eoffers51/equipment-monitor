#pragma once

/*
 * events: what the other tasks send to the control task (ADR-006: main/events.h).
 * T08 has one event, the analysis window; T11 adds the button events, T13 the faults.
 * Plain data only: an event is copied into the queue, so it must not point at anything.
 */

#include "analysis.h"

typedef enum {
    EVT_WINDOW = 0, /* one 50 ms analysis window from the sampler (T08) */
} app_evt_type_t;

typedef struct {
    app_evt_type_t type;
    union {
        analysis_result_t window; /* EVT_WINDOW */
    };
} app_evt_t;
