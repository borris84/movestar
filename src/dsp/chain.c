#include "chain.h"
#include "limiter.h"

#include "rnnoise.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FULL_SCALE 32768.0
#define PI 3.14159265358979323846
#define GAIN_SMOOTH_SECONDS 0.01
#define KNEE_DB 6.0f
#define AGC_BLOCK 480
#define AGC_GATE_DB -50.0f /* quieter than this is not boosted further */
#define AGC_MIN_DB -20.0f
#define AGC_DOWN_SECONDS 0.1
#define AGC_UP_SECONDS 1.5
#define DENOISE_RESTART_FRAMES 3 /* silence that flushes its internal delay */
/* the model delays by two frames, and collecting a frame costs one more */
#define DENOISE_LATENCY (3 * MV_CHAIN_FRAME)

typedef struct {
    double b0, b1, b2, a1, a2, z1, z2;
} biquad_t;

struct mv_chain {
    mv_chain_cfg_t cfg;
    DenoiseState *denoise;
    float in[MV_CHAIN_FRAME], out[MV_CHAIN_FRAME];
    int fill;
    float gain, gain_target, gain_step;
    biquad_t eq[3];
    float reduction; /* compressor, dB */
    float attack, release;
    float agc_db, agc_applied; /* wanted and present gain */
    double agc_energy;
    int agc_count;
    mv_limiter_t limiter;
};

static float from_db(float db) { return powf(10.0f, db / 20.0f); }

static float clampf(float v, float low, float high) {
    if (!(v >= low)) return low; /* also catches not-a-number */
    return v > high ? high : v;
}

/* ---------------------------------------------------------------- settings */

static void chain_defaults(mv_chain_cfg_t *c) {
    memset(c, 0, sizeof(*c));
    c->low = (mv_band_t){120, 0, 0.7f};
    c->mid = (mv_band_t){1000, 0, 1.0f};
    c->high = (mv_band_t){3000, 0, 0.7f};
    c->threshold_db = -20;
    c->ratio = 3;
    c->attack_ms = 10;
    c->release_ms = 150;
    c->agc_target_db = -18;
    c->agc_max_db = 20;
    c->limit_db = -3;
}

void mv_proc_defaults(mv_proc_cfg_t *p) {
    chain_defaults(&p->tx);
    chain_defaults(&p->rx);
    p->sidetone_on = 0;
    p->sidetone_db = -10;
    p->duck_on_tx = 1;
}

/* Read `count` comma separated numbers; returns the text after them. */
static const char *numbers(const char *s, float *v, int count) {
    for (int i = 0; i < count; i++) {
        char *end;
        v[i] = strtof(s, &end);
        if (end == s) return NULL;
        s = end;
        if (i + 1 < count) {
            if (*s != ',') return NULL;
            s++;
        }
    }
    return s;
}

#define CHAIN_NUMBERS 21

static void chain_from(const float *v, mv_chain_cfg_t *c) {
    c->denoise = v[0] != 0;
    c->gain_db = clampf(v[1], -20, 30);
    c->eq_on = v[2] != 0;
    c->low = (mv_band_t){clampf(v[3], 40, 800), clampf(v[4], -15, 15), 0.7f};
    c->mid = (mv_band_t){clampf(v[5], 150, 5000), clampf(v[6], -15, 15), clampf(v[7], 0.3f, 6)};
    c->high = (mv_band_t){clampf(v[8], 800, 12000), clampf(v[9], -15, 15), 0.7f};
    c->comp_on = v[10] != 0;
    c->threshold_db = clampf(v[11], -50, 0);
    c->ratio = clampf(v[12], 1, 20);
    c->attack_ms = clampf(v[13], 1, 200);
    c->release_ms = clampf(v[14], 10, 2000);
    c->makeup_db = clampf(v[15], 0, 24);
    c->agc_on = v[16] != 0;
    c->agc_target_db = clampf(v[17], -36, -6);
    c->agc_max_db = clampf(v[18], 0, 30);
    c->limit_on = v[19] != 0;
    c->limit_db = clampf(v[20], -20, 0);
}

int mv_proc_parse(const char *s, mv_proc_cfg_t *p) {
    float tx[CHAIN_NUMBERS], rx[CHAIN_NUMBERS], side[2], duck[1];
    if (!(s = numbers(s, tx, CHAIN_NUMBERS)) || *s++ != '|') return 0;
    if (!(s = numbers(s, rx, CHAIN_NUMBERS)) || *s++ != '|') return 0;
    if (!(s = numbers(s, side, 2)) || *s++ != '|') return 0;
    if (!(s = numbers(s, duck, 1)) || *s) return 0;
    chain_from(tx, &p->tx);
    chain_from(rx, &p->rx);
    p->tx.agc_on = p->tx.limit_on = 0;
    p->sidetone_on = side[0] != 0;
    p->sidetone_db = clampf(side[1], -40, 0);
    p->duck_on_tx = duck[0] != 0;
    return 1;
}

/* ------------------------------------------------------------------ pieces */

/* Robert Bristow-Johnson's audio EQ cookbook. kind: 0 low shelf, 1 peak,
 * 2 high shelf. The filter's memory is kept. */
static void design(biquad_t *f, int kind, const mv_band_t *band) {
    double freq = band->freq < MV_CHAIN_RATE * 0.45 ? band->freq : MV_CHAIN_RATE * 0.45;
    double a = pow(10.0, band->gain_db / 40.0), w = 2 * PI * freq / MV_CHAIN_RATE;
    double cs = cos(w), sn = sin(w);
    double b0, b1, b2, a0, a1, a2;
    if (kind == 1) {
        double alpha = sn / (2 * band->q);
        b0 = 1 + alpha * a;
        b1 = -2 * cs;
        b2 = 1 - alpha * a;
        a0 = 1 + alpha / a;
        a1 = -2 * cs;
        a2 = 1 - alpha / a;
    } else {
        double alpha = sn / 2 * sqrt(2.0); /* shelf slope 1 */
        double k = 2 * sqrt(a) * alpha, s = kind == 0 ? 1 : -1;
        b0 = a * ((a + 1) - s * (a - 1) * cs + k);
        b1 = 2 * s * a * ((a - 1) - s * (a + 1) * cs);
        b2 = a * ((a + 1) - s * (a - 1) * cs - k);
        a0 = (a + 1) + s * (a - 1) * cs + k;
        a1 = -2 * s * ((a - 1) + s * (a + 1) * cs);
        a2 = (a + 1) + s * (a - 1) * cs - k;
    }
    f->b0 = b0 / a0;
    f->b1 = b1 / a0;
    f->b2 = b2 / a0;
    f->a1 = a1 / a0;
    f->a2 = a2 / a0;
}

static float filter(biquad_t *f, float x) {
    double y = f->b0 * x + f->z1;
    f->z1 = f->b1 * x - f->a1 * y + f->z2;
    f->z2 = f->b2 * x - f->a2 * y;
    return (float)y;
}

/* Noise removal: collect a frame, emit the previous result. */
static void remove_noise(mv_chain_t *c, float *x, size_t n) {
    for (size_t i = 0; i < n; i++) {
        float v = x[i];
        x[i] = c->out[c->fill];
        c->in[c->fill] = v;
        if (++c->fill == MV_CHAIN_FRAME) {
            rnnoise_process_frame(c->denoise, c->out, c->in);
            c->fill = 0;
        }
    }
}

/* Slowly bring the level towards the target. */
static void automatic_gain(mv_chain_t *c, float *x, size_t n) {
    for (size_t i = 0; i < n; i++) {
        c->agc_energy += (double)x[i] * x[i];
        if (++c->agc_count == AGC_BLOCK) {
            double rms = sqrt(c->agc_energy / AGC_BLOCK) / FULL_SCALE;
            float level = (float)(20 * log10(rms + 1e-9));
            if (level > AGC_GATE_DB) {
                float want = clampf(c->cfg.agc_target_db - level, AGC_MIN_DB, c->cfg.agc_max_db);
                double seconds = want < c->agc_db ? AGC_DOWN_SECONDS : AGC_UP_SECONDS;
                c->agc_db += (want - c->agc_db) *
                             (float)(1 - exp(-(double)AGC_BLOCK / MV_CHAIN_RATE / seconds));
            }
            c->agc_energy = 0;
            c->agc_count = 0;
        }
        /* glide between block values */
        c->agc_applied += (c->agc_db - c->agc_applied) * (1.0f / AGC_BLOCK);
        x[i] *= from_db(c->agc_applied);
    }
}

/* Feed forward, peak sensing, soft knee. */
static void compress(mv_chain_t *c, float *x, size_t n) {
    float slope = 1.0f - 1.0f / c->cfg.ratio;
    for (size_t i = 0; i < n; i++) {
        float level = 20.0f * log10f(fabsf(x[i]) / (float)FULL_SCALE + 1e-6f);
        float over = level - c->cfg.threshold_db;
        float want = 0;
        if (over >= KNEE_DB / 2) want = over * slope;
        else if (over > -KNEE_DB / 2)
            want = (over + KNEE_DB / 2) * (over + KNEE_DB / 2) / (2 * KNEE_DB) * slope;
        float k = want > c->reduction ? c->attack : c->release;
        c->reduction = want + (c->reduction - want) * k;
        x[i] *= from_db(c->cfg.makeup_db - c->reduction);
    }
}

/* ------------------------------------------------------------------- chain */

void mv_chain_restart(mv_chain_t *c) {
    if (c->denoise) {
        /* flush its delay so that nothing old comes out later */
        float zero[MV_CHAIN_FRAME] = {0}, out[MV_CHAIN_FRAME];
        for (int i = 0; i < DENOISE_RESTART_FRAMES; i++)
            rnnoise_process_frame(c->denoise, out, zero);
    }
    memset(c->in, 0, sizeof(c->in));
    memset(c->out, 0, sizeof(c->out));
    c->fill = 0;
    for (int i = 0; i < 3; i++) c->eq[i].z1 = c->eq[i].z2 = 0;
    c->reduction = 0;
    c->gain = c->gain_target;
    c->agc_energy = 0;
    c->agc_count = 0;
    c->agc_applied = c->agc_db; /* the gain found so far is kept */
    mv_limiter_reset(&c->limiter);
}

void mv_chain_configure(mv_chain_t *c, const mv_chain_cfg_t *cfg) {
    mv_chain_cfg_t old = c->cfg;
    c->cfg = *cfg;
    c->gain_target = from_db(cfg->gain_db);
    design(&c->eq[0], 0, &cfg->low);
    design(&c->eq[1], 1, &cfg->mid);
    design(&c->eq[2], 2, &cfg->high);
    c->attack = (float)exp(-1.0 / (cfg->attack_ms * 0.001 * MV_CHAIN_RATE));
    c->release = (float)exp(-1.0 / (cfg->release_ms * 0.001 * MV_CHAIN_RATE));
    if (cfg->denoise && !old.denoise) {
        memset(c->in, 0, sizeof(c->in));
        memset(c->out, 0, sizeof(c->out));
        c->fill = 0;
    }
    if (cfg->eq_on && !old.eq_on)
        for (int i = 0; i < 3; i++) c->eq[i].z1 = c->eq[i].z2 = 0;
    if (cfg->comp_on && !old.comp_on) c->reduction = 0;
    if (cfg->agc_on && !old.agc_on) {
        c->agc_db = c->agc_applied = 0;
        c->agc_energy = 0;
        c->agc_count = 0;
    }
    if (cfg->limit_on && (!old.limit_on || cfg->limit_db != old.limit_db))
        mv_limiter_init(&c->limiter, (float)(FULL_SCALE * pow(10.0, cfg->limit_db / 20.0)),
                        MV_CHAIN_RATE);
}

mv_chain_t *mv_chain_create(void) {
    mv_chain_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->denoise = rnnoise_create(NULL);
    if (!c->denoise) {
        free(c);
        return NULL;
    }
    c->gain = c->gain_target = 1.0f;
    c->gain_step = (float)(1 - exp(-1.0 / (GAIN_SMOOTH_SECONDS * MV_CHAIN_RATE)));
    mv_proc_cfg_t d;
    mv_proc_defaults(&d);
    mv_limiter_init(&c->limiter, 32767.0f, MV_CHAIN_RATE);
    mv_chain_configure(c, &d.tx);
    mv_chain_restart(c);
    return c;
}

void mv_chain_destroy(mv_chain_t *c) {
    if (!c) return;
    rnnoise_destroy(c->denoise);
    free(c);
}

void mv_chain_process(mv_chain_t *c, float *x, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!isfinite(x[i])) x[i] = 0;
    if (c->cfg.denoise) remove_noise(c, x, n);
    if (c->cfg.agc_on) automatic_gain(c, x, n);
    for (size_t i = 0; i < n; i++) {
        c->gain += (c->gain_target - c->gain) * c->gain_step;
        x[i] *= c->gain;
    }
    if (c->cfg.eq_on)
        for (size_t i = 0; i < n; i++)
            x[i] = filter(&c->eq[2], filter(&c->eq[1], filter(&c->eq[0], x[i])));
    if (c->cfg.comp_on) compress(c, x, n);
    if (c->cfg.limit_on) mv_limiter_process(&c->limiter, x, x, n);
}

size_t mv_chain_latency(const mv_chain_t *c) {
    return (c->cfg.denoise ? DENOISE_LATENCY : 0) +
           (c->cfg.limit_on ? (size_t)c->limiter.lookahead : 0);
}
