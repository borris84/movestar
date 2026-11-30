#include "ptt.h"

#include <string.h>

void mv_ptt_init(mv_ptt_t *p) {
    memset(p, 0, sizeof(*p));
    p->timeout_frames = MV_PTT_TIMEOUT_FRAMES;
    p->level_db = -20;
}

static mv_cue_kind_t key_cue(const mv_ptt_t *p, int down) {
    if (p->style == MV_KEY_SILENT) return MV_CUE_NONE;
    if (p->style == MV_KEY_CLICK) return MV_CUE_CLICK;
    return down ? MV_CUE_KEY : MV_CUE_UNKEY;
}

static void force_release(mv_ptt_t *p, mv_release_t why) {
    p->blocked_id = p->active_id;
    p->release_reason = why;
    p->release_seq++;
    p->state = MV_PTT_IDLE;
    mv_cue_play(&p->cue, MV_CUE_ALERT, MV_PTT_ALERT_DB);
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
            mv_cue_play(&p->cue, key_cue(p, 1), p->level_db);
        }
        break;
    case MV_PTT_TONE:
    case MV_PTT_GUARD:
        if (key_id != p->active_id) { /* let go early: nothing was sent */
            p->state = MV_PTT_IDLE;
            mv_cue_stop(&p->cue);
            break;
        }
        p->pos += (uint32_t)frames;
        /* transmitting waits for the key-down sound, if any, then the guard */
        if (p->state == MV_PTT_TONE && p->pos > mv_cue_length(key_cue(p, 1))) {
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
            mv_cue_play(&p->cue, key_cue(p, 0), p->level_db);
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
    memset(tone, 0, (size_t)frames * sizeof(float));
    mv_cue_mix(&p->cue, frames, tone);
    return out;
}
