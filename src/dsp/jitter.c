#include "jitter.h"

#include "ulaw.h"

#include <string.h>

#define TOLERANCE_MS 10
#define RESYNC_MS 3000
#define GAP_JUMP_MS 200

void mv_jitter_reset(mv_jitter_t *j) {
    unsigned late = j->late, concealed = j->concealed, skipped = j->skipped;
    memset(j, 0, sizeof(*j));
    j->late = late;
    j->concealed = concealed;
    j->skipped = skipped;
}

static int count(const mv_jitter_t *j) {
    int n = 0;
    for (int i = 0; i < MV_JITTER_SLOTS; i++) n += j->slot[i].used;
    return n;
}

/* Index of the earliest buffered frame, or -1. */
static int earliest(const mv_jitter_t *j) {
    int best = -1;
    for (int i = 0; i < MV_JITTER_SLOTS; i++)
        if (j->slot[i].used &&
            (best < 0 || (int32_t)(j->slot[i].ts - j->slot[best].ts) < 0))
            best = i;
    return best;
}

static void put_one(mv_jitter_t *j, uint32_t ts, const uint8_t *data, size_t len, uint64_t now) {
    if (j->state == MV_JB_PLAYING) {
        int32_t ahead = (int32_t)(ts - j->next_ts);
        if (ahead > RESYNC_MS || ahead < -RESYNC_MS) {
            mv_jitter_reset(j);
        } else if (ahead < -TOLERANCE_MS) {
            j->late++;
            return;
        }
    }
    if (j->state == MV_JB_IDLE) {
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
    j->slot[free_slot].used = 1;
    memset(j->slot[free_slot].data, MV_ULAW_SILENCE, MV_FRAME_SAMPLES);
    memcpy(j->slot[free_slot].data, data, len);
}

void mv_jitter_put(mv_jitter_t *j, uint32_t ts, const uint8_t *data, size_t len, uint64_t now) {
    for (size_t at = 0; at < len; at += MV_FRAME_SAMPLES, ts += MV_FRAME_MS) {
        size_t n = len - at < MV_FRAME_SAMPLES ? len - at : MV_FRAME_SAMPLES;
        put_one(j, ts, data + at, n, now);
    }
}

void mv_jitter_end(mv_jitter_t *j) {
    if (j->state != MV_JB_IDLE) j->ended = 1;
}

static int silence(mv_jitter_t *j, uint8_t *out) {
    memset(out, MV_ULAW_SILENCE, MV_FRAME_SAMPLES);
    j->concealed++;
    return 1;
}

int mv_jitter_get(mv_jitter_t *j, uint8_t out[MV_FRAME_SAMPLES], uint64_t now) {
    if (j->state == MV_JB_IDLE) return 0;
    if (j->state == MV_JB_BUFFERING) {
        if (count(j) < MV_JITTER_START_FRAMES && !j->ended &&
            now - j->first_ms < MV_JITTER_START_MS)
            return 0;
        int first = earliest(j);
        if (first < 0) {
            j->state = MV_JB_IDLE;
            return 0;
        }
        j->next_ts = j->slot[first].ts;
        j->state = MV_JB_PLAYING;
    }
    if (count(j) > MV_JITTER_MAX_FRAMES) {
        while (count(j) > MV_JITTER_START_FRAMES) {
            j->slot[earliest(j)].used = 0;
            j->skipped++;
        }
        j->next_ts = j->slot[earliest(j)].ts;
    }

    for (;;) {
        int i = earliest(j);
        if (i < 0) {
            /* Nothing left. Wait without advancing, so a late frame still plays
             * (the delay grows to fit the path). */
            if (j->ended || j->empties >= MV_JITTER_MAX_EMPTY) {
                j->state = MV_JB_IDLE;
                return 0;
            }
            j->empties++;
            return silence(j, out);
        }
        int32_t ahead = (int32_t)(j->slot[i].ts - j->next_ts);
        if (ahead < -TOLERANCE_MS) {
            j->slot[i].used = 0;
            j->late++;
            continue;
        }
        if (ahead > GAP_JUMP_MS) j->next_ts = j->slot[i].ts, ahead = 0;
        if (ahead <= TOLERANCE_MS) {
            memcpy(out, j->slot[i].data, MV_FRAME_SAMPLES);
            j->slot[i].used = 0;
            j->next_ts = j->slot[i].ts + MV_FRAME_MS;
            j->empties = 0;
            return 1;
        }
        /* a hole with later audio behind it: lost */
        j->next_ts += MV_FRAME_MS;
        return silence(j, out);
    }
}
