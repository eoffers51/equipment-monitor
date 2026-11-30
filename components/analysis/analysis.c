#include "analysis.h"

#include <math.h>

void analysis_init(analysis_t *a, uint32_t rate_hz, uint32_t window_ms)
{
    *a = (analysis_t){0}; /* every field 0 / false: no gravity estimate yet, empty window */
    a->window_samples = (rate_hz * window_ms) / 1000U;
    if (a->window_samples == 0U) {
        a->window_samples = 1U;
    }
}

void analysis_set_rate(analysis_t *a, uint32_t rate_hz, uint32_t window_ms)
{
    analysis_t fresh;
    analysis_init(&fresh, rate_hz, window_ms);
    /* Everything from the fresh state except the gravity filter. */
    for (int i = 0; i < 3; i++) {
        fresh.est[i] = a->est[i];
    }
    fresh.seeded = a->seeded;
    *a = fresh;
}

void analysis_feed_accel(analysis_t *a, int32_t x, int32_t y, int32_t z)
{
    const float in[3] = {(float)x, (float)y, (float)z};

    /* Seed the estimate with the first sample: starting from 0 would make the first
     * second look like a 1 g "vibration" until the filter catches up. */
    if (!a->seeded) {
        for (int i = 0; i < 3; i++) {
            a->est[i] = in[i];
        }
        a->seeded = true;
    }

    float sq = 0.0F;
    for (int i = 0; i < 3; i++) {
        a->est[i] += (in[i] - a->est[i]) * ANALYSIS_EMA_ALPHA;
        const float d = in[i] - a->est[i];
        sq += d * d;
    }

    /* float accumulator: the worst case is 50 × 3 × 65535² ≈ 6.4e11 (offset-corrected inputs can span ~65535 LSB),
     * far beyond INT32_MAX (2.1e9) but tiny for float (max 3.4e38). float keeps 24 bits (~7 digits) and an RMS needs
     * ~3, so rounding is negligible. The ESP32-S3 has a single-precision FPU: a few cycles per sample. */
    a->sum_sq += sq;
    a->n_accel++;
}

void analysis_feed_temp(analysis_t *a, int32_t centi)
{
    a->temp_sum += centi; /* int64: costs nothing here and can never overflow, whatever the window length */
    a->n_temp++;
}

bool analysis_window_ready(analysis_t *a, analysis_result_t *out)
{
    if (a->n_accel < a->window_samples) {
        return false;
    }

    const float rms_lsb = sqrtf(a->sum_sq / (float)a->n_accel);
    out->rms_lsb = rms_lsb;
    out->rms_mg = (uint32_t)(rms_lsb * 1000.0F / ANALYSIS_LSB_PER_G + 0.5F);
    out->n_accel = a->n_accel;
    out->n_temp = a->n_temp;

    if (a->n_temp > 0U) {
        /* Round to nearest, also for negative temperatures (C division truncates toward 0). */
        const int64_t n = (int64_t)a->n_temp;
        const int64_t half = (a->temp_sum >= 0) ? n / 2 : -(n / 2);
        out->temp_mean_centi = (int32_t)((a->temp_sum + half) / n);
    } else {
        out->temp_mean_centi = 0;
    }

    a->sum_sq = 0.0F;
    a->n_accel = 0U;
    a->temp_sum = 0;
    a->n_temp = 0U;
    return true;
}
