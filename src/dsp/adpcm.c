#include "adpcm.h"

static const int STEP[49] = {16,  17,  19,  21,  23,  25,   28,   31,   34,   37,
                             41,  45,  50,  55,  60,  66,   73,   80,   88,   97,
                             107, 118, 130, 143, 157, 173,  190,  209,  230,  253,
                             279, 307, 337, 371, 408, 449,  494,  544,  598,  658,
                             724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552};
static const int SHIFT[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

void mv_adpcm_reset(mv_adpcm_t *s) {
    s->signal = 0;
    s->index = 0;
}

static int step_decode(mv_adpcm_t *s, int code) {
    int step = STEP[s->index];
    int diff = step >> 3;
    if (code & 4) diff += step;
    if (code & 2) diff += step >> 1;
    if (code & 1) diff += step >> 2;
    /* This rounding step and the symmetric clamp are how Asterisk's codec does
     * it (the node's end). Without them the two predictors drift apart. */
    diff += (code >> 1) & step & 1;
    s->signal += (code & 8) ? -diff : diff;
    if (s->signal > 2047) s->signal = 2047;
    if (s->signal < -2047) s->signal = -2047;
    s->index += SHIFT[code & 7];
    if (s->index < 0) s->index = 0;
    if (s->index > 48) s->index = 48;
    return s->signal * 16;
}

static int step_encode(mv_adpcm_t *s, int sample) {
    int step = STEP[s->index];
    int diff = (sample >> 4) - s->signal;
    int code = 0;
    if (diff < 0) {
        code = 8;
        diff = -diff;
    }
    if (diff >= step) {
        code |= 4;
        diff -= step;
    }
    if (diff >= step >> 1) {
        code |= 2;
        diff -= step >> 1;
    }
    if (diff >= step >> 2) code |= 1;
    step_decode(s, code); /* track what the far end will reconstruct */
    return code;
}

void mv_adpcm_encode(mv_adpcm_t *s, const int16_t *in, size_t samples, uint8_t *out) {
    for (size_t i = 0; i + 1 < samples; i += 2) {
        int high = step_encode(s, in[i]);
        int low = step_encode(s, in[i + 1]);
        out[i / 2] = (uint8_t)((high << 4) | low);
    }
}

void mv_adpcm_decode(mv_adpcm_t *s, const uint8_t *in, size_t bytes, int16_t *out) {
    for (size_t i = 0; i < bytes; i++) {
        out[2 * i] = (int16_t)step_decode(s, in[i] >> 4);
        out[2 * i + 1] = (int16_t)step_decode(s, in[i] & 0x0F);
    }
}
