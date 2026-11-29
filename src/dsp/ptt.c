#include "ptt.h"

#include <math.h>
#include <string.h>

#define AMPLITUDE 3277.0f /* -20 dBFS */
#define RAMP (MV_PTT_RATE * 3 / 1000)
#define ALERT_ON (MV_PTT_RATE * 100 / 1000)
#define ALERT_PERIOD (MV_PTT_RATE * 160 / 1000)
#define ALERT_BEEPS 3

void mv_ptt_init(mv_ptt_t *p) {
    memset(p, 0, sizeof(*p));
    p->timeout_frames = MV_PTT_TIMEOUT_FRAMES;
}

static void play(mv_ptt_t *p, mv_tone_t t) {
    p->tone = t;
    p->tone_pos = 0;
    p->tone_phase = 0.0f;
}

static void render_tone(mv_ptt_t *p, int frames, float *out) {
    for (int i = 0; i < frames; i++) {
        out[i] = 0.0f;
        if (p->tone == MV_TONE_NONE) continue;
        uint32_t at = p->tone_pos, len = MV_PTT_TONE_FRAMES;
        float hz = p->tone == MV_TONE_KEY ? 1000.0f : 600.0f;
        if (p->tone == MV_TONE_ALERT) {
            hz = 400.0f;
            len = ALERT_ON;
            at = p->tone_pos % ALERT_PERIOD;
        }
        if (at < len) {
            float env = 1.0f;
            if (at < RAMP) env = (float)at / RAMP;
            else if (at > len - RAMP) env = (float)(len - at) / RAMP;
            out[i] = sinf(p->tone_phase) * AMPLITUDE * env;
            p->tone_phase += 2.0f * (float)M_PI * hz / MV_PTT_RATE;
            if (p->tone_phase > 2.0f * (float)M_PI) p->tone_phase -= 2.0f * (float)M_PI;
        }
        p->tone_pos++;
        uint32_t total = p->tone == MV_TONE_ALERT ? ALERT_PERIOD * ALERT_BEEPS
                                                  : MV_PTT_TONE_FRAMES;
        if (p->tone_pos >= total) p->tone = MV_TONE_NONE;
    }
}

static void force_release(mv_ptt_t *p, mv_release_t why) {
    p->blocked_id = p->active_id;
    p->release_reason = why;
    p->release_seq++;
    p->state = MV_PTT_IDLE;
    play(p, MV_TONE_ALERT);
}

mv_ptt_out_t mv_ptt_block(mv_ptt_t *p, uint32_t key_id, mv_release_t hold, int frames,
                          float *tone) {
    mv_ptt_out_t out = {0, 0};

    if (hold != MV_RELEASE_NONE) {
        if (p->state != MV_PTT_IDLE) {
            out.end = p->state == MV_PTT_TX;
            force_release(p, hold);
        }
        if (key_id) p->blocked_id = key_id;
    }

    switch (p->state) {
    case MV_PTT_IDLE:
        if (hold == MV_RELEASE_NONE && key_id && key_id != p->blocked_id) {
            p->active_id = key_id;
            p->state = MV_PTT_TONE;
            p->pos = 0;
            play(p, MV_TONE_KEY);
        }
        break;
    case MV_PTT_TONE:
    case MV_PTT_GUARD:
        if (key_id != p->active_id) { /* let go early: nothing was sent */
            p->state = MV_PTT_IDLE;
            p->tone = MV_TONE_NONE;
            break;
        }
        p->pos += (uint32_t)frames;
        if (p->state == MV_PTT_TONE && p->pos > MV_PTT_TONE_FRAMES) {
            p->state = MV_PTT_GUARD;
            p->pos = 0;
        } else if (p->state == MV_PTT_GUARD && p->pos >= MV_PTT_GUARD_FRAMES) {
            p->state = MV_PTT_TX;
            p->tx_frames = 0;
        }
        break;
    case MV_PTT_TX:
        if (key_id != p->active_id) {
            p->state = MV_PTT_IDLE;
            out.end = 1;
            play(p, MV_TONE_UNKEY);
            break;
        }
        p->tx_frames += (uint32_t)frames;
        if (p->tx_frames > p->timeout_frames) {
            /* this block is not captured: the alert tone starts in it */
            out.end = 1;
            force_release(p, MV_RELEASE_TIMEOUT);
            break;
        }
        out.capture = 1;
        break;
    }
    render_tone(p, frames, tone);
    return out;
}
