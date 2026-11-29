#include "ulaw.h"

#define BIAS 0x84
#define CLIP 32635

uint8_t mv_ulaw_encode(int16_t sample) {
    int s = sample, sign = 0;
    if (s < 0) {
        s = -s;
        sign = 0x80;
    }
    if (s > CLIP) s = CLIP;
    s += BIAS;
    int exponent = 7;
    for (int mask = 0x4000; exponent > 0 && !(s & mask); mask >>= 1) exponent--;
    int mantissa = (s >> (exponent + 3)) & 0x0F;
    return (uint8_t)~(sign | (exponent << 4) | mantissa);
}

int16_t mv_ulaw_decode(uint8_t code) {
    int u = (uint8_t)~code;
    int s = ((((u & 0x0F) << 3) + BIAS) << ((u >> 4) & 7)) - BIAS;
    return (int16_t)((u & 0x80) ? -s : s);
}

int16_t mv_ulaw_level_at_or_below(double ceiling) {
    int best = 0;
    for (int c = 0; c < 256; c++) {
        int v = mv_ulaw_decode((uint8_t)c);
        if (v > best && v <= ceiling) best = v;
    }
    return (int16_t)best;
}
