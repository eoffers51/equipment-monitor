#pragma once

/*
 * events: what the other tasks send to the control task (ADR-006: main/events.h).
 * T08: the analysis window. T10: button events from the tick ISR. T13: I2C faults. A sensor that
 * fails its bring-up at boot is a fault too (§6: "faults, including sensor/I2C faults").
 * Plain data only: an event is copied into the queue, so it must not point at anything.
 */

#include <stdint.h>

#include "analysis.h"
#include "button_decoder.h"

typedef enum {
    EVT_WINDOW = 0, /* one 50 ms analysis window from the sampler (T08) */
    EVT_BUTTON,     /* one decoded button event from the 1 kHz tick ISR (T10) */
    EVT_FAULT,      /* a fault for the black box: I2C error counter crossed a step, or a sensor failed at boot */
} app_evt_type_t;

/* Also the `arg` of the black-box fault record, so the numbers must not change. */
typedef enum {
    APP_FAULT_I2C = 0,      /* failed MPU or BMP280 reads; count = total since boot */
    APP_FAULT_MPU_INIT = 1, /* the MPU-6050 did not come up at boot: no vibration; count = HAL bus errors so far */
    APP_FAULT_BMP_INIT = 2, /* the BMP280 did not come up at boot: no temperature; count as above */
} app_fault_kind_t;

/* A fault report. Sent at a crossing, not per error: an unplugged SDA makes ~10 errors per second,
 * and one record per error would push every other event out of the 64-entry black box. */
typedef struct {
    app_fault_kind_t kind;
    uint32_t count;
} app_fault_evt_t;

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
        app_fault_evt_t fault;    /* EVT_FAULT */
    };
} app_evt_t;
