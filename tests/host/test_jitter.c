#include "check.h"
#include "jitter.h"

static mv_jitter_t j;
static uint8_t out[MV_CODEC_MAX_PAYLOAD];
static size_t len;

static void put(uint32_t ts, int tag, uint64_t now) {
    uint8_t f[3] = {(uint8_t)tag, 0, 0};
    mv_jitter_put(&j, ts, f, sizeof(f), 20, now);
}
/* -1 nothing, 255 conceal, else the packet's tag */
static int get(uint64_t now) {
    switch (mv_jitter_get(&j, out, &len, now)) {
    case MV_JB_AUDIO: CHECK(len == 3); return out[0];
    case MV_JB_LOST: return 255;
    default: return -1;
    }
}

/* Run `n` packets whose arrival is delayed by up to `spread` ms, playing in real
 * time. Returns packets lost to lateness or overflow in the second half. */
static unsigned simulate(int n, int spread) {
    static uint64_t arrive[4000];
    uint32_t seed = 11;
    mv_jitter_init(&j);
    for (int i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        arrive[i] = 1000 + 20u * (unsigned)i + (spread ? (seed >> 8) % (unsigned)spread : 0);
    }
    unsigned half = 0;
    int sent = 0;
    char done[4000] = {0};
    uint64_t next_play = 1000;
    for (uint64_t t = 1000; t < 1000 + 20u * (unsigned)n + 600; t++) {
        for (int i = sent > 20 ? sent - 20 : 0; i < n; i++) {
            if (arrive[i] > t + 400) break;
            if (!done[i] && arrive[i] <= t) {
                put(20u * (unsigned)i, i & 127, t);
                done[i] = 1;
                if (i > sent) sent = i;
            }
        }
        if (t >= next_play) {
            if (get(t) >= 0) next_play += 20;
            else next_play = t + 5;
        }
        if (t == 1000 + 10u * (unsigned)n) half = j.late + j.skipped;
    }
    return j.late + j.skipped - half;
}

int main(void) {
    mv_jitter_init(&j);
    CHECK(get(0) == -1 && j.target_ms == MV_JITTER_START_MS);

    /* waits for the target depth, then plays in timestamp order */
    put(1000, 1, 1000);
    put(1040, 3, 1040);
    put(1020, 2, 1041);
    CHECK(get(1042) == -1);
    put(1060, 4, 1060);
    CHECK(get(1061) == 1 && get(1081) == 2 && get(1101) == 3 && get(1121) == 4);

    /* an empty buffer is bridged without advancing: a late packet still plays */
    CHECK(get(1141) == 255 && get(1161) == 255);
    put(1080, 5, 1170);
    CHECK(get(1181) == 5);

    /* a lost packet becomes one concealed frame */
    put(1120, 7, 1190);
    CHECK(get(1201) == 255 && get(1221) == 7);

    /* ... and gives up after a few empties */
    for (int i = 0; i < MV_JITTER_MAX_EMPTY; i++) CHECK(get(1241) == 255);
    CHECK(get(1300) == -1 && j.state == MV_JB_IDLE);

    /* a short burst starts after the target plus a margin */
    mv_jitter_init(&j);
    put(5000, 9, 5000);
    CHECK(get(5000 + MV_JITTER_START_MS) == -1);
    CHECK(get(5000 + MV_JITTER_START_MS + 40) == 9);

    /* the end mark drains and stops at once */
    mv_jitter_init(&j);
    put(100, 1, 100);
    put(120, 2, 120);
    mv_jitter_end(&j);
    CHECK(get(121) == 1 && get(141) == 2 && get(161) == -1);

    /* duplicates and stale packets are dropped; timestamps may be a little off */
    mv_jitter_init(&j);
    put(103, 1, 103);
    put(103, 8, 104);
    put(118, 2, 118);
    put(141, 3, 141);
    put(162, 4, 162);
    CHECK(get(163) == 1 && get(183) == 2 && get(203) == 3);
    unsigned late = j.late;
    put(103, 8, 204);
    CHECK(j.late == late + 1);
    CHECK(get(223) == 4);

    /* too much backlog is trimmed to the target */
    mv_jitter_init(&j);
    for (int i = 0; i < 30; i++) put(1000 + 20u * (unsigned)i, i + 1, 2000);
    int first = get(2001);
    CHECK(first > 1 && j.skipped > 0);
    /* more packets than slots never overflows */
    for (int i = 0; i < 500; i++) put(9000 + 20u * (unsigned)i, 1, 12000);
    CHECK(get(12001) != -2);

    /* big jumps resynchronise, including across timestamp wrap */
    mv_jitter_init(&j);
    for (int i = 0; i < 4; i++) put(0xFFFFFFC0u + 20u * (unsigned)i, i + 1, 100 + 20u * (unsigned)i);
    CHECK(get(200) == 1 && get(220) == 2 && get(240) == 3 && get(260) == 4);
    for (int i = 0; i < 10; i++) put(900000 + 20u * (unsigned)i, i + 11, 900100 + 20u * (unsigned)i);
    CHECK(get(900400) == 11);

    /* bad sizes and durations are ignored */
    mv_jitter_init(&j);
    uint8_t big[MV_CODEC_MAX_PAYLOAD + 1] = {0};
    mv_jitter_put(&j, 0, big, sizeof(big), 20, 0);
    mv_jitter_put(&j, 0, big, 0, 20, 0);
    mv_jitter_put(&j, 0, big, 10, 0, 0);
    CHECK(j.state == MV_JB_IDLE);

    /* the delay target follows the path */
    unsigned bad = simulate(3000, 0);
    printf("steady path: target %d ms, %u dropped\n", j.target_ms, bad);
    CHECK(bad == 0 && j.target_ms == MV_JITTER_START_MS);
    /* on a steady path it comes down, one step per over */
    mv_jitter_init(&j);
    for (int over = 0; over < 5; over++) {
        uint64_t base = 10000u * (unsigned)(over + 1);
        for (int i = 0; i < 50; i++) {
            put((uint32_t)base + 20u * (unsigned)i, 1, base + 20u * (unsigned)i);
            get(base + 20u * (unsigned)i);
        }
        mv_jitter_end(&j);
        for (int i = 0; i < 20; i++) get(base + 1000 + 20u * (unsigned)i);
        CHECK(j.state == MV_JB_IDLE);
    }
    CHECK(j.target_ms == MV_JITTER_MIN_MS);
    bad = simulate(3000, 100);
    printf("100 ms of jitter: target %d ms, %u of 1500 dropped, %u concealed\n", j.target_ms,
           bad, j.concealed);
    CHECK(j.target_ms >= 100 && bad < 15);

    puts("ok");
    return 0;
}
