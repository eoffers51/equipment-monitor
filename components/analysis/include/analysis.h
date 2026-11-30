#pragma once

/* analysis: hardware-free signal analysis (TASKS.md T08-T09, §2).
 * Plain C11, no ESP-IDF or FreeRTOS headers (ADR-006), so the host tests build it with gcc.
 * The caller owns the state (no malloc, §9): one analysis_t per signal chain. */

#include <stdbool.h>
#include <stdint.h>

/* MPU-6050 at ±2 g: nominal sensitivity from the datasheet (this board measured 16353..16659, T06). */
#define ANALYSIS_LSB_PER_G 16384.0F

/* Gravity filter: est += (x - est) * alpha, alpha = 1/256 → time constant ≈ 256 samples. */
#define ANALYSIS_EMA_ALPHA (1.0F / 256.0F)

typedef struct {
    uint32_t rms_mg;         /* RMS of the dynamic acceleration magnitude, milli-g */
    float rms_lsb;           /* the same in LSB, unrounded (host tests check it to 1 %) */
    int32_t temp_mean_centi; /* mean temperature, °C × 100 (0 if n_temp == 0) */
    uint32_t n_accel;        /* accelerometer samples in this window */
    uint32_t n_temp;         /* temperature samples in this window */
} analysis_result_t;

typedef struct {
    float est[3];            /* gravity / DC estimate per axis, LSB */
    bool seeded;             /* est[] holds the first sample yet? */
    uint32_t window_samples; /* accelerometer samples per window (rate × window_ms / 1000) */
    float sum_sq;            /* Σ(dx² + dy² + dz²) in this window, LSB² */
    uint32_t n_accel;
    int64_t temp_sum; /* Σ temperatures, centi-°C */
    uint32_t n_temp;
} analysis_t;

/* rate_hz × window_ms / 1000 must be ≥ 1 (1000 Hz × 50 ms = 50 samples). */
void analysis_init(analysis_t *a, uint32_t rate_hz, uint32_t window_ms);

/* T15: change the window length for a new sample rate (1 kHz / 50 ms active, 10 Hz / 500 ms standby).
 * The window in progress is dropped (its samples came at the old rate); the gravity estimate is KEPT,
 * so the first standby window does not see gravity as a 1 g "vibration". */
void analysis_set_rate(analysis_t *a, uint32_t rate_hz, uint32_t window_ms);

/* One accelerometer sample, offset-corrected, in LSB. int32: raw int16 minus the offset can leave the int16 range. */
void analysis_feed_accel(analysis_t *a, int32_t x, int32_t y, int32_t z);

/* One temperature sample, °C × 100. */
void analysis_feed_temp(analysis_t *a, int32_t centi);

/* Returns true exactly once per full window and fills *out; then starts the next window.
 * The gravity estimate is NOT reset between windows. */
bool analysis_window_ready(analysis_t *a, analysis_result_t *out);
