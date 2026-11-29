#include "limiter.h"

#include <math.h>

#define N (MV_LIMITER_LOOKAHEAD + 1)
#define RELEASE_SECONDS 0.1

void mv_limiter_reset(mv_limiter_t *l) {
    for (int i = 0; i < N; i++) {
        l->delay[i] = 0.0f;
        l->need[i] = 1.0f;
        l->held[i] = 1.0f;
    }
    l->previous = 1.0f;
    l->pos = 0;
}

void mv_limiter_init(mv_limiter_t *l, float ceiling, int sample_rate) {
    l->ceiling = ceiling;
    l->release = (float)exp(-1.0 / (RELEASE_SECONDS * sample_rate));
    mv_limiter_reset(l);
}

/* Why this cannot overshoot: every held[] value in the averaging window covers
 * (in its minimum) the sample now leaving the delay line, so their mean is never
 * more than the gain that sample requires. */
void mv_limiter_process(mv_limiter_t *l, const float *in, float *out, size_t n) {
    for (size_t i = 0; i < n; i++) {
        float x = in[i];
        if (!isfinite(x)) x = 0.0f;
        float mag = fabsf(x);
        l->delay[l->pos] = x;
        l->need[l->pos] = mag > l->ceiling ? l->ceiling / mag : 1.0f;

        float lowest = 1.0f;
        for (int k = 0; k < N; k++)
            if (l->need[k] < lowest) lowest = l->need[k];
        float released = 1.0f - (1.0f - l->previous) * l->release;
        float g = lowest < released ? lowest : released;
        l->previous = g;
        l->held[l->pos] = g;

        float sum = 0.0f;
        for (int k = 0; k < N; k++) sum += l->held[k];

        l->pos = (l->pos + 1) % N;
        float y = l->delay[l->pos] * (sum / N); /* oldest sample */
        /* guards against rounding in the mean */
        if (y > l->ceiling) y = l->ceiling;
        else if (y < -l->ceiling) y = -l->ceiling;
        out[i] = y;
    }
}
