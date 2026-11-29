#include "check.h"
#include "ptt.h"

#include <math.h>

#define BLOCK 128
static mv_ptt_t p;
static float tone[BLOCK];

typedef struct {
    int captured, ends, toned_while_capturing, first_capture_block, tone_blocks;
} run_t;

static run_t run(uint32_t key, mv_release_t hold, int blocks) {
    run_t r = {0, 0, 0, -1, 0};
    for (int b = 0; b < blocks; b++) {
        mv_ptt_out_t o = mv_ptt_block(&p, key, hold, BLOCK, tone);
        float peak = 0;
        for (int i = 0; i < BLOCK; i++) peak = fmaxf(peak, fabsf(tone[i]));
        if (peak > 0) r.tone_blocks++;
        if (o.capture) {
            if (r.first_capture_block < 0) r.first_capture_block = b;
            r.captured++;
            if (peak > 0) r.toned_while_capturing++;
        }
        r.ends += o.end;
    }
    return r;
}

int main(void) {
    mv_ptt_init(&p);
    run_t r = run(0, MV_RELEASE_NONE, 10);
    CHECK(r.captured == 0 && r.tone_blocks == 0);

    /* key: tone, guard, then capture, never both at once */
    r = run(1, MV_RELEASE_NONE, 200);
    CHECK(r.toned_while_capturing == 0 && r.tone_blocks > 0 && r.ends == 0);
    CHECK(r.first_capture_block * BLOCK >= MV_PTT_TONE_FRAMES + MV_PTT_GUARD_FRAMES);
    CHECK(r.first_capture_block * BLOCK <
          MV_PTT_TONE_FRAMES + MV_PTT_GUARD_FRAMES + 4 * BLOCK);
    /* release: one end mark, no further capture, then the tone */
    r = run(0, MV_RELEASE_NONE, 100);
    CHECK(r.ends == 1 && r.captured == 0 && r.tone_blocks > 0 && p.release_seq == 0);

    /* a quick tap during the tone or the guard sends nothing and ends silently */
    for (int held = 1; held * BLOCK < MV_PTT_TONE_FRAMES + MV_PTT_GUARD_FRAMES; held += 3) {
        mv_ptt_init(&p);
        r = run(2, MV_RELEASE_NONE, held);
        run_t after = run(0, MV_RELEASE_NONE, 50);
        CHECK(r.captured + after.captured == 0 && after.ends == 0 && after.tone_blocks == 0);
    }

    /* re-keyed between two blocks: the first over still ends */
    mv_ptt_init(&p);
    run(3, MV_RELEASE_NONE, 100);
    r = run(4, MV_RELEASE_NONE, 100);
    CHECK(r.ends == 1 && r.captured > 0 && r.toned_while_capturing == 0);

    /* time-out: forced off, and the same press cannot key again */
    mv_ptt_init(&p);
    p.timeout_frames = 50 * BLOCK;
    r = run(5, MV_RELEASE_NONE, 400);
    CHECK(r.captured == 50 && r.ends == 1 && p.release_seq == 1);
    CHECK(p.release_reason == MV_RELEASE_TIMEOUT && p.state == MV_PTT_IDLE);
    CHECK(r.toned_while_capturing == 0);
    r = run(6, MV_RELEASE_NONE, 100); /* a new press is fine */
    CHECK(r.captured > 0);

    /* background, stall or disconnect: ends the over and blocks that press */
    const mv_release_t holds[] = {MV_RELEASE_BACKGROUND, MV_RELEASE_UI_STALLED,
                                  MV_RELEASE_NOT_CONNECTED};
    for (int h = 0; h < 3; h++) {
        mv_ptt_init(&p);
        run(7, MV_RELEASE_NONE, 100);
        r = run(7, holds[h], 3);
        CHECK(r.captured == 0 && r.ends == 1 && p.release_reason == holds[h]);
        r = run(7, MV_RELEASE_NONE, 100); /* condition clears, old press repeats */
        CHECK(r.captured == 0);
        /* pressed while not allowed: stays blocked afterwards */
        run(8, holds[h], 3);
        r = run(8, MV_RELEASE_NONE, 100);
        CHECK(r.captured == 0 && p.state == MV_PTT_IDLE);
    }
    CHECK((uint32_t)MV_PTT_TIMEOUT_FRAMES == 180u * 44100u);
    puts("ok");
    return 0;
}
