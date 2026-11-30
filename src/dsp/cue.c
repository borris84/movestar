#include "cue.h"

#include <math.h>

#define MS(x) (MV_CUE_RATE * (x) / 1000)
#define RAMP MS(3)
#define ALERT_ON MS(100)
#define ALERT_PERIOD MS(160)

uint32_t mv_cue_length(mv_cue_kind_t kind) {
    switch (kind) {
    case MV_CUE_KEY:
    case MV_CUE_UNKEY: return MS(60);
    case MV_CUE_CLICK: return MS(8);
    case MV_CUE_ALERT: return ALERT_PERIOD * 3;
    case MV_CUE_END_BEEP: return MS(100);
    case MV_CUE_END_CHIRP: return MS(140);
    default: return 0;
    }
}

void mv_cue_play(mv_cue_t *c, mv_cue_kind_t kind, int level_db) {
    c->kind = kind;
    c->pos = 0;
    c->phase = 0.0f;
    c->amplitude = 32767.0f * powf(10.0f, (float)level_db / 20.0f);
}

void mv_cue_stop(mv_cue_t *c) { c->kind = MV_CUE_NONE; }

void mv_cue_mix(mv_cue_t *c, int frames, float *out) {
    for (int i = 0; i < frames && c->kind != MV_CUE_NONE; i++) {
        uint32_t total = mv_cue_length(c->kind);
        /* position within the current note, and that note's length */
        uint32_t at = c->pos, len = total;
        float hz = 1000.0f, ramp = (float)RAMP;
        switch (c->kind) {
        case MV_CUE_UNKEY: hz = 600.0f; break;
        case MV_CUE_CLICK: hz = 2000.0f, ramp = (float)MS(1); break;
        case MV_CUE_ALERT:
            hz = 400.0f;
            at = c->pos % ALERT_PERIOD;
            len = ALERT_ON;
            break;
        case MV_CUE_END_BEEP: hz = 880.0f; break;
        case MV_CUE_END_CHIRP:
            len = total / 2;
            at = c->pos % len;
            hz = c->pos < len ? 700.0f : 1050.0f;
            break;
        default: break;
        }
        if (at < len) {
            float env = 1.0f;
            if ((float)at < ramp) env = (float)at / ramp;
            else if ((float)(len - at) < ramp) env = (float)(len - at) / ramp;
            out[i] += sinf(c->phase) * c->amplitude * env;
            c->phase += 2.0f * (float)M_PI * hz / MV_CUE_RATE;
            if (c->phase > 2.0f * (float)M_PI) c->phase -= 2.0f * (float)M_PI;
        }
        if (++c->pos >= total) c->kind = MV_CUE_NONE;
    }
}
