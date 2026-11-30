/* Measures the resampler's frequency response and attacks the limiter. */
#include "check.h"
#include "limiter.h"
#include "resample.h"

#include <math.h>
#include <stdint.h>

#define PASS_HZ 3600.0
#define STOP_HZ 4000.0

/* Amplitude of the `hz` component of x, by correlating over a Hann window. */
static double component(const float *x, size_t n, double hz, double rate) {
    double re = 0, im = 0, w_sum = 0;
    for (size_t i = 0; i < n; i++) {
        double w = 0.5 - 0.5 * cos(2 * M_PI * (double)i / (double)(n - 1));
        re += w * x[i] * cos(2 * M_PI * hz * (double)i / rate);
        im += w * x[i] * sin(2 * M_PI * hz * (double)i / rate);
        w_sum += w;
    }
    return 2.0 * sqrt(re * re + im * im) / w_sum;
}

static double rms(const float *x, size_t n) {
    double s = 0;
    for (size_t i = 0; i < n; i++) s += (double)x[i] * x[i];
    return sqrt(s / (double)n);
}

static float in[44100 * 2], out[44100 * 2];

/* Resample one second of a unit tone; return the settled part of the output. */
static size_t tone(mv_resampler_t *r, int in_rate, double hz, const float **settled) {
    for (int i = 0; i < in_rate; i++) in[i] = (float)sin(2 * M_PI * hz * i / in_rate);
    mv_resampler_reset(r);
    size_t n = 0, at = 0;
    while (at < (size_t)in_rate) { /* uneven chunks */
        size_t c = 1 + (at * 7) % 300;
        if (at + c > (size_t)in_rate) c = (size_t)in_rate - at;
        n += mv_resampler_process(r, in + at, c, out + n);
        at += c;
    }
    *settled = out + n / 4;
    return n / 2;
}

static double db(double a) { return 20 * log10(a + 1e-12); }

int main(void) {
    const float *y;
    mv_resampler_t *down = mv_resampler_create(44100, 8000, PASS_HZ, STOP_HZ);
    mv_resampler_t *up = mv_resampler_create(8000, 44100, PASS_HZ, STOP_HZ);
    CHECK(down && up);

    /* output counts are exact over a second */
    tone(down, 44100, 1000, &y);
    mv_resampler_reset(down);
    CHECK(mv_resampler_process(down, in, 44100, out) == 8000);
    mv_resampler_reset(up);
    CHECK(mv_resampler_process(up, in, 8000, out) == 44100);

    /* mic -> network: flat to 3.6 kHz ... */
    for (double hz = 100; hz <= PASS_HZ; hz += 175) {
        size_t n = tone(down, 44100, hz, &y);
        CHECK(fabs(db(component(y, n, hz, 8000))) < 0.1);
    }
    /* ... and nothing from 4 kHz up survives or aliases */
    double worst = -200;
    for (double hz = STOP_HZ; hz < 22000; hz += 97) {
        size_t n = tone(down, 44100, hz, &y);
        double level = db(rms(y, n) * sqrt(2.0));
        if (level > worst) worst = level;
    }
    printf("downsampler stopband: %.1f dB\n", worst);
    CHECK(worst < -80);

    /* network -> speaker: flat, and the images above 4 kHz are removed */
    for (double hz = 100; hz <= 3500; hz += 170) {
        size_t n = tone(up, 8000, hz, &y);
        CHECK(fabs(db(component(y, n, hz, 44100))) < 0.1);
        for (int k = 1; k <= 2; k++) {
            CHECK(db(component(y, n, 8000.0 * k - hz, 44100)) < -80);
            CHECK(db(component(y, n, 8000.0 * k + hz, 44100)) < -80);
        }
    }

    /* the tail is long enough to flush the filter */
    mv_resampler_reset(down);
    static float z[4096];
    for (int i = 0; i < 4096; i++) in[i] = 1.0f;
    mv_resampler_process(down, in, 4096, out);
    size_t tail = mv_resampler_tail(down);
    CHECK(tail < 4096);
    size_t got = mv_resampler_process(down, z, tail, out);
    CHECK(got > 0 && fabsf(out[got - 1]) < 0.01f);
    mv_resampler_destroy(down);
    mv_resampler_destroy(up);

    /* limiter: no input may exceed the ceiling */
    mv_limiter_t l;
    const float ceiling = 18000;
    mv_limiter_init(&l, ceiling, 8000);
    static float a[80000], b[80000];
    uint32_t seed = 1;
    for (int i = 0; i < 80000; i++) {
        seed = seed * 1103515245u + 12345u;
        float noise = (float)((int)(seed >> 16) - 32768) * 8.0f;
        if (i < 20000) a[i] = (i / 4) & 1 ? 1e6f : -1e6f;       /* huge square */
        else if (i < 40000) a[i] = noise;                       /* loud noise */
        else if (i < 60000) a[i] = (i % 97 == 0) ? 3e7f : 100;  /* lone spikes */
        else a[i] = noise * (float)(i - 60000) / 5000.0f;       /* ramp */
    }
    a[41000] = INFINITY;
    a[41001] = NAN;
    mv_limiter_process(&l, a, b, 80000);
    for (int i = 0; i < 80000; i++) CHECK(fabsf(b[i]) <= ceiling);

    /* quiet audio passes through unchanged, delayed by the look-ahead */
    mv_limiter_reset(&l);
    for (int i = 0; i < 8000; i++) a[i] = 17000.0f * (float)sin(2 * M_PI * 440 * i / 8000.0);
    mv_limiter_process(&l, a, b, 8000);
    for (int i = l.lookahead; i < 8000; i++) CHECK(fabsf(b[i] - a[i - l.lookahead]) < 0.01f);

    /* a loud tone is held near the ceiling (limited, not crushed), and the level
     * recovers afterwards */
    mv_limiter_reset(&l);
    for (int i = 0; i < 16000; i++)
        a[i] = (i < 8000 ? 36000.0f : 1000.0f) * (float)sin(2 * M_PI * 440 * i / 8000.0);
    mv_limiter_process(&l, a, b, 16000);
    double loud = rms(b + 2000, 4000) * sqrt(2.0);
    printf("limited tone amplitude: %.4f of ceiling\n", loud / ceiling);
    /* an RMS estimate can read a hair over: the samples miss the sine's crest */
    CHECK(loud > ceiling * 0.9 && loud < ceiling * 1.01);
    CHECK(fabs(rms(b + 14000, 2000) * sqrt(2.0) - 1000) < 20);

    /* the same guarantee, with 2 ms of look-ahead, at every codec rate */
    const int rates[3] = {8000, 16000, 48000};
    for (int r = 0; r < 3; r++) {
        mv_limiter_init(&l, ceiling, rates[r]);
        CHECK(l.lookahead == rates[r] / 500);
        for (int i = 0; i < 80000; i++) {
            seed = seed * 1103515245u + 12345u;
            a[i] = (float)((int)(seed >> 16) - 32768) * ((i / 3000) % 2 ? 40.0f : 0.3f);
        }
        mv_limiter_process(&l, a, b, 80000);
        for (int i = 0; i < 80000; i++) CHECK(fabsf(b[i]) <= ceiling);
        mv_limiter_reset(&l);
        for (int i = 0; i < 4000; i++) a[i] = 9000.0f * (float)sin(i * 0.1);
        mv_limiter_process(&l, a, b, 4000);
        for (int i = l.lookahead; i < 4000; i++) CHECK(fabsf(b[i] - a[i - l.lookahead]) < 0.01f);
    }
    puts("ok");
    return 0;
}
