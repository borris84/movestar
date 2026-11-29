#include "check.h"
#include "jitter.h"
#include "ulaw.h"

static mv_jitter_t j;
static uint8_t out[MV_FRAME_SAMPLES];

static void put(uint32_t ts, int tag, uint64_t now) {
    uint8_t f[MV_FRAME_SAMPLES];
    memset(f, tag, sizeof(f));
    mv_jitter_put(&j, ts, f, sizeof(f), now);
}
/* -1 nothing, 0xFF silence, else the frame's tag */
static int get(uint64_t now) { return mv_jitter_get(&j, out, now) ? out[0] : -1; }

int main(void) {
    mv_jitter_reset(&j);
    CHECK(get(0) == -1);

    /* waits for four frames, then plays in timestamp order */
    put(1000, 1, 0);
    put(1040, 3, 5);
    put(1020, 2, 8);
    CHECK(get(10) == -1);
    put(1060, 4, 12);
    CHECK(get(15) == 1 && get(35) == 2 && get(55) == 3 && get(75) == 4);

    /* an empty buffer is bridged without advancing: a late frame still plays */
    CHECK(get(95) == 0xFF && get(115) == 0xFF);
    put(1080, 5, 120);
    CHECK(get(135) == 5);

    /* a lost frame becomes one frame of silence */
    put(1120, 7, 140);
    CHECK(get(155) == 0xFF && get(175) == 7);

    /* ... and gives up after a few empties */
    for (int i = 0; i < MV_JITTER_MAX_EMPTY; i++) CHECK(get(200) == 0xFF);
    CHECK(get(300) == -1 && j.state == MV_JB_IDLE);

    /* a short burst starts after the start timeout */
    put(5000, 9, 1000);
    CHECK(get(1050) == -1 && get(1000 + MV_JITTER_START_MS) == 9);

    /* the end mark drains and stops at once */
    mv_jitter_reset(&j);
    put(100, 1, 0);
    put(120, 2, 0);
    mv_jitter_end(&j);
    CHECK(get(1) == 1 && get(21) == 2 && get(41) == -1);

    /* duplicates and stale frames are dropped; timestamps may be a little off */
    mv_jitter_reset(&j);
    put(103, 1, 0);
    put(103, 8, 0);
    put(118, 2, 0);
    put(141, 3, 0);
    put(162, 4, 0);
    CHECK(get(1) == 1 && get(2) == 2 && get(3) == 3);
    unsigned late = j.late;
    put(103, 8, 4);
    CHECK(j.late == late + 1);
    CHECK(get(5) == 4);

    /* too much backlog is trimmed to the start depth */
    mv_jitter_reset(&j);
    for (int i = 0; i < 30; i++) put(1000 + 20u * i, i + 1, 0);
    CHECK(get(1) == 30 - MV_JITTER_START_FRAMES + 1);
    /* more frames than slots never overflows */
    for (int i = 0; i < 500; i++) put(9000 + 20u * i, 1, 2);
    CHECK(get(3) != -2);

    /* big jumps resynchronise, including across timestamp wrap */
    mv_jitter_reset(&j);
    for (int i = 0; i < 4; i++) put(0xFFFFFFC0u + 20u * i, i + 1, 0);
    CHECK(get(1) == 1 && get(2) == 2 && get(3) == 3 && get(4) == 4);
    for (int i = 0; i < 4; i++) put(900000 + 20u * i, i + 11, 10);
    CHECK(get(200) == 11);

    /* a 40 ms payload is split into two frames */
    mv_jitter_reset(&j);
    uint8_t two[320];
    memset(two, 5, 160);
    memset(two + 160, 6, 160);
    mv_jitter_put(&j, 0, two, sizeof(two), 0);
    mv_jitter_end(&j);
    CHECK(get(1) == 5 && get(2) == 6 && get(3) == -1);

    puts("ok");
    return 0;
}
