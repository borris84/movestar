#include "resample.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Design margin above the 80 dB requirement. */
#define ATTENUATION_DB 86.0

struct mv_resampler {
    int up, down;   /* L and M */
    int per_phase;  /* taps in each polyphase branch */
    float *taps;    /* [up][per_phase], newest input first */
    float *history; /* 2 * per_phase: each sample stored twice */
    int pos;
    int phase;
};

static int gcd(int a, int b) {
    while (b) {
        int t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static double bessel_i0(double x) {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 200; k++) {
        double f = x / (2.0 * k);
        term *= f * f;
        sum += term;
        if (term < sum * 1e-18) break;
    }
    return sum;
}

mv_resampler_t *mv_resampler_create(int in_rate, int out_rate, double pass_hz, double stop_hz) {
    mv_resampler_t *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    int g = gcd(in_rate, out_rate);
    r->up = out_rate / g;
    r->down = in_rate / g;

    double fs = (double)in_rate * r->up; /* rate the prototype filter runs at */
    double width = 2.0 * M_PI * (stop_hz - pass_hz) / fs;
    double cutoff = (pass_hz + stop_hz) / 2.0 / fs; /* cycles per sample */
    double beta = 0.1102 * (ATTENUATION_DB - 8.7);
    int n = (int)ceil((ATTENUATION_DB - 8.0) / (2.285 * width)) + 1;
    r->per_phase = (n + r->up - 1) / r->up;
    n = r->per_phase * r->up;

    r->taps = calloc((size_t)n, sizeof(float));
    r->history = calloc((size_t)r->per_phase * 2, sizeof(float));
    if (!r->taps || !r->history) {
        mv_resampler_destroy(r);
        return NULL;
    }
    double centre = (n - 1) / 2.0, norm = bessel_i0(beta);
    for (int i = 0; i < n; i++) {
        double t = i - centre;
        double x = 2.0 * M_PI * cutoff * t;
        double sinc = fabs(t) < 1e-9 ? 2.0 * cutoff : sin(x) / (M_PI * t);
        double u = t / (centre + 0.5);
        double window = bessel_i0(beta * sqrt(fmax(0.0, 1.0 - u * u))) / norm;
        /* gain of `up` restores the level lost to zero stuffing */
        r->taps[(i % r->up) * r->per_phase + i / r->up] = (float)(sinc * window * r->up);
    }
    return r;
}

void mv_resampler_destroy(mv_resampler_t *r) {
    if (!r) return;
    free(r->taps);
    free(r->history);
    free(r);
}

void mv_resampler_reset(mv_resampler_t *r) {
    memset(r->history, 0, (size_t)r->per_phase * 2 * sizeof(float));
    r->pos = 0;
    r->phase = 0;
}

size_t mv_resampler_process(mv_resampler_t *r, const float *in, size_t n, float *out) {
    size_t written = 0;
    int k = r->per_phase;
    for (size_t i = 0; i < n; i++) {
        r->pos = r->pos ? r->pos - 1 : k - 1;
        r->history[r->pos] = r->history[r->pos + k] = in[i];
        const float *x = r->history + r->pos; /* x[0] is the newest sample */
        while (r->phase < r->up) {
            const float *h = r->taps + (size_t)r->phase * (size_t)k;
            float a = 0, b = 0, c = 0, d = 0;
            int j = 0;
            for (; j + 4 <= k; j += 4) {
                a += h[j] * x[j];
                b += h[j + 1] * x[j + 1];
                c += h[j + 2] * x[j + 2];
                d += h[j + 3] * x[j + 3];
            }
            for (; j < k; j++) a += h[j] * x[j];
            out[written++] = (a + b) + (c + d);
            r->phase += r->down;
        }
        r->phase -= r->up;
    }
    return written;
}

size_t mv_resampler_tail(const mv_resampler_t *r) { return (size_t)r->per_phase; }
