/* Receive buffer for 20 ms mu-law frames: absorbs network jitter, reorders by
 * timestamp and paces playout. Single threaded. */
#ifndef MV_JITTER_H
#define MV_JITTER_H

#include <stddef.h>
#include <stdint.h>

#define MV_FRAME_SAMPLES 160 /* 20 ms at 8 kHz */
#define MV_FRAME_MS 20
#define MV_JITTER_SLOTS 64
#define MV_JITTER_START_FRAMES 4  /* 80 ms before playout starts ... */
#define MV_JITTER_START_MS 120    /* ... or this long after the first frame */
#define MV_JITTER_MAX_FRAMES 15   /* beyond 300 ms, skip ahead */
#define MV_JITTER_MAX_EMPTY 5     /* silence frames before giving up */

typedef enum { MV_JB_IDLE = 0, MV_JB_BUFFERING, MV_JB_PLAYING } mv_jitter_state_t;

typedef struct {
    struct {
        uint32_t ts;
        uint8_t used;
        uint8_t data[MV_FRAME_SAMPLES];
    } slot[MV_JITTER_SLOTS];
    mv_jitter_state_t state;
    uint32_t next_ts;
    uint64_t first_ms;
    int ended, empties;
    unsigned late, concealed, skipped; /* statistics */
} mv_jitter_t;

void mv_jitter_reset(mv_jitter_t *j);
/* A payload longer than one frame is split. */
void mv_jitter_put(mv_jitter_t *j, uint32_t ts, const uint8_t *data, size_t len, uint64_t now_ms);
/* The far end has stopped transmitting: play out what is left. */
void mv_jitter_end(mv_jitter_t *j);
/* Fetch the next 20 ms. Returns 0 when there is nothing to play. */
int mv_jitter_get(mv_jitter_t *j, uint8_t out[MV_FRAME_SAMPLES], uint64_t now_ms);

#endif
