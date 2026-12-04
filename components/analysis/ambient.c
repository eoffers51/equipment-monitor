#include "ambient.h"

static bool plausible(const ambient_t *a, int32_t centi)
{
    return centi >= a->cfg.min_centi && centi <= a->cfg.max_centi;
}

bool ambient_init(ambient_t *a, const ambient_cfg_t *cfg)
{
    *a = (ambient_t){.cfg = *cfg};
    return cfg->min_centi <= cfg->default_centi && cfg->default_centi <= cfg->max_centi && cfg->learn_windows >= 1U &&
           cfg->step_centi >= 1;
}

bool ambient_restore(ambient_t *a, int32_t centi)
{
    if (!plausible(a, centi)) {
        return false;
    }
    a->known = true;
    a->centi = centi;
    return true;
}

ambient_result_t ambient_feed(ambient_t *a, int32_t mean_centi, bool may_lower)
{
    if (!a->known) {
        a->sum += mean_centi; /* int64: cannot overflow, whatever learn_windows is */
        a->n++;
        if (a->n < a->cfg.learn_windows) {
            return AMBIENT_UNCHANGED;
        }
        const int32_t mean = (int32_t)(a->sum / (int64_t)a->n);
        a->known = true;
        if (!plausible(a, mean)) {
            a->centi = a->cfg.default_centi;
            return AMBIENT_DEFAULTED;
        }
        a->centi = mean;
        return AMBIENT_MEASURED;
    }

    /* Steps, not every colder reading: the window noise would otherwise move the baseline (and
     * re-init the thresholds) every 50 ms. */
    if (!may_lower || mean_centi > a->centi - a->cfg.step_centi) {
        return AMBIENT_UNCHANGED;
    }
    const int32_t target = (mean_centi < a->cfg.min_centi) ? a->cfg.min_centi : mean_centi;
    if (target >= a->centi) {
        return AMBIENT_UNCHANGED; /* already at the floor */
    }
    a->centi = target;
    return AMBIENT_LOWERED;
}

bool ambient_known(const ambient_t *a)
{
    return a->known;
}

int32_t ambient_value(const ambient_t *a)
{
    return a->centi;
}
