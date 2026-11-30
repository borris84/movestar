#include "jitter.h"

#include <string.h>

#define TOLERANCE_MS 10
#define RESYNC_MS 3000
#define GAP_JUMP_MS 200
#define STEP_MS 20
#define SHRINK_AFTER 25 /* arrivals: half a second */

void mv_jitter_reset(mv_jitter_t *j) {
    for (int i = 0; i < MV_JITTER_SLOTS; i++) j->slot[i].used = 0;
    j->state = MV_JB_IDLE;
    j->ended = j->empties = 0;
}

void mv_jitter_init(mv_jitter_t *j) {
    memset(j, 0, sizeof(*j));
    j->target_ms = MV_JITTER_START_MS;
}

/* Index of the earliest buffered packet, or -1. */
static int earliest(const mv_jitter_t *j) {
    int best = -1;
    for (int i = 0; i < MV_JITTER_SLOTS; i++)
        if (j->slot[i].used &&
            (best < 0 || (int32_t)(j->slot[i].ts - j->slot[best].ts) < 0))
            best = i;
    return best;
}

static int buffered_ms(const mv_jitter_t *j) {
    int ms = 0;
    for (int i = 0; i < MV_JITTER_SLOTS; i++)
        if (j->slot[i].used) ms += j->slot[i].ms;
    return ms;
}

static int clamp_target(int ms) {
    if (ms < MV_JITTER_MIN_MS) return MV_JITTER_MIN_MS;
    return ms > MV_JITTER_MAX_MS ? MV_JITTER_MAX_MS : ms;
}

/* The delay needed to cover the recent spread of arrival times. */
static int wanted_ms(mv_jitter_t *j, uint32_t ts, uint64_t now) {
    int32_t d = (int32_t)((uint32_t)now - ts);
    if (j->delays) {
        int32_t last = j->delay[(j->delay_at + MV_JITTER_WINDOW - 1) % MV_JITTER_WINDOW];
        if (d - last > RESYNC_MS || last - d > RESYNC_MS) j->delays = j->delay_at = 0;
    }
    j->delay[j->delay_at] = d;
    j->delay_at = (j->delay_at + 1) % MV_JITTER_WINDOW;
    if (j->delays < MV_JITTER_WINDOW) j->delays++;
    int32_t low = d, high = d;
    for (int i = 0; i < j->delays; i++) {
        if (j->delay[i] < low) low = j->delay[i];
        if (j->delay[i] > high) high = j->delay[i];
    }
    int spread = high - low;
    return clamp_target((spread + STEP_MS + STEP_MS - 1) / STEP_MS * STEP_MS);
}

void mv_jitter_put(mv_jitter_t *j, uint32_t ts, const uint8_t *data, size_t len, int ms,
                   uint64_t now) {
    if (!len || len > MV_CODEC_MAX_PAYLOAD || ms <= 0 || ms > 120) return;
    int wanted = wanted_ms(j, ts, now);
    if (wanted > j->target_ms) j->target_ms = wanted; /* grow at once */

    if (j->state == MV_JB_PLAYING) {
        int32_t ahead = (int32_t)(ts - j->next_ts);
        if (ahead > RESYNC_MS || ahead < -RESYNC_MS) {
            mv_jitter_reset(j);
        } else if (ahead < -TOLERANCE_MS) {
            j->late++;
            j->target_ms = clamp_target(j->target_ms + STEP_MS);
            return;
        }
    }
    if (j->state == MV_JB_IDLE) {
        /* shrink slowly: at most one step per over, and only on evidence */
        if (wanted < j->target_ms && j->delays >= SHRINK_AFTER)
            j->target_ms = clamp_target(j->target_ms - STEP_MS);
        j->state = MV_JB_BUFFERING;
        j->first_ms = now;
        j->empties = 0;
    }
    j->ended = 0;

    int free_slot = -1;
    for (int i = 0; i < MV_JITTER_SLOTS; i++) {
        if (!j->slot[i].used) {
            if (free_slot < 0) free_slot = i;
            continue;
        }
        int32_t d = (int32_t)(ts - j->slot[i].ts);
        if (d <= TOLERANCE_MS && d >= -TOLERANCE_MS) return; /* duplicate */
    }
    if (free_slot < 0) {
        free_slot = earliest(j);
        j->skipped++;
    }
    j->slot[free_slot].ts = ts;
    j->slot[free_slot].len = (uint16_t)len;
    j->slot[free_slot].ms = (uint16_t)ms;
    j->slot[free_slot].used = 1;
    memcpy(j->slot[free_slot].data, data, len);
}

void mv_jitter_end(mv_jitter_t *j) {
    if (j->state != MV_JB_IDLE) j->ended = 1;
}

static mv_jitter_result_t lost(mv_jitter_t *j) {
    j->concealed++;
    return MV_JB_LOST;
}

mv_jitter_result_t mv_jitter_get(mv_jitter_t *j, uint8_t *out, size_t *len, uint64_t now) {
    *len = 0;
    if (j->state == MV_JB_IDLE) return MV_JB_NONE;
    if (j->state == MV_JB_BUFFERING) {
        if (buffered_ms(j) < j->target_ms && !j->ended &&
            now - j->first_ms < (uint64_t)j->target_ms + 2 * STEP_MS)
            return MV_JB_NONE;
        int first = earliest(j);
        if (first < 0) {
            j->state = MV_JB_IDLE;
            return MV_JB_NONE;
        }
        j->next_ts = j->slot[first].ts;
        j->state = MV_JB_PLAYING;
    }
    if (buffered_ms(j) > j->target_ms + MV_JITTER_EXCESS_MS) {
        while (buffered_ms(j) > j->target_ms) {
            j->slot[earliest(j)].used = 0;
            j->skipped++;
        }
        j->next_ts = j->slot[earliest(j)].ts;
    }

    for (;;) {
        int i = earliest(j);
        if (i < 0) {
            /* Nothing left. Wait without advancing, so a late packet still
             * plays (the delay grows to fit the path). */
            if (j->ended || j->empties >= MV_JITTER_MAX_EMPTY) {
                j->state = MV_JB_IDLE;
                return MV_JB_NONE;
            }
            j->empties++;
            return lost(j);
        }
        int32_t ahead = (int32_t)(j->slot[i].ts - j->next_ts);
        if (ahead < -TOLERANCE_MS) {
            j->slot[i].used = 0;
            j->late++;
            continue;
        }
        if (ahead > GAP_JUMP_MS) j->next_ts = j->slot[i].ts, ahead = 0;
        if (ahead <= TOLERANCE_MS) {
            *len = j->slot[i].len;
            memcpy(out, j->slot[i].data, *len);
            j->slot[i].used = 0;
            j->next_ts = j->slot[i].ts + j->slot[i].ms;
            j->empties = 0;
            return MV_JB_AUDIO;
        }
        /* a hole with later audio behind it: lost */
        j->next_ts += STEP_MS;
        return lost(j);
    }
}
