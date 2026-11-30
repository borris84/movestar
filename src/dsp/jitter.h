/* Adaptive receive buffer: absorbs network jitter, reorders by timestamp and
 * paces playout. It holds encoded packets, so that stateful codecs decode in
 * order. Single threaded. */
#ifndef MV_JITTER_H
#define MV_JITTER_H

#include "codec.h"

#include <stddef.h>
#include <stdint.h>

#define MV_JITTER_SLOTS 64
#define MV_JITTER_MIN_MS 40
#define MV_JITTER_START_MS 80 /* the initial delay target */
#define MV_JITTER_MAX_MS 200
#define MV_JITTER_EXCESS_MS 220 /* backlog beyond the target before skipping */
#define MV_JITTER_MAX_EMPTY 5   /* concealed frames before giving up */
#define MV_JITTER_WINDOW 64     /* arrivals the delay target is based on */

typedef enum { MV_JB_IDLE = 0, MV_JB_BUFFERING, MV_JB_PLAYING } mv_jitter_state_t;
typedef enum { MV_JB_NONE = 0, MV_JB_AUDIO, MV_JB_LOST } mv_jitter_result_t;

typedef struct {
    struct {
        uint32_t ts;
        uint16_t len, ms;
        uint8_t used;
        uint8_t data[MV_CODEC_MAX_PAYLOAD];
    } slot[MV_JITTER_SLOTS];
    mv_jitter_state_t state;
    uint32_t next_ts;
    uint64_t first_ms;
    int ended, empties;
    int target_ms;
    int32_t delay[MV_JITTER_WINDOW]; /* arrival time minus timestamp */
    int delays, delay_at;
    unsigned late, concealed, skipped; /* statistics */
} mv_jitter_t;

/* Empty the buffer and forget what was learned about the path. */
void mv_jitter_init(mv_jitter_t *j);
/* Empty the buffer; keep the learned delay target and statistics. */
void mv_jitter_reset(mv_jitter_t *j);
/* One packet of `ms` milliseconds. */
void mv_jitter_put(mv_jitter_t *j, uint32_t ts, const uint8_t *data, size_t len, int ms,
                   uint64_t now_ms);
/* The far end has stopped transmitting: play out what is left. */
void mv_jitter_end(mv_jitter_t *j);
/* What to play next: a packet, a gap to conceal, or nothing. out must hold
 * MV_CODEC_MAX_PAYLOAD bytes. */
mv_jitter_result_t mv_jitter_get(mv_jitter_t *j, uint8_t *out, size_t *len, uint64_t now_ms);

#endif
