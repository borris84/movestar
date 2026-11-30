#include "codec.h"

#include "adpcm.h"
#include "ulaw.h"

#include "g722.h"
#include "gsm.h"
#include <opus.h>

#include <stdlib.h>
#include <string.h>

#define OPUS_BITRATE 32000
#define CONCEAL_FADE 0.6f /* gain per consecutive lost frame */
#define CONCEAL_FRAMES 4

/* IAX2 format bits (Asterisk's AST_FORMAT_*). */
static const mv_codec_info_t INFO[MV_CODEC_COUNT] = {
    [MV_CODEC_SLIN16] = {"slin16", "SLIN16", 1ull << 15, 16000, 320, 0.0f},
    [MV_CODEC_G722] = {"g722", "G.722", 1ull << 12, 16000, 320, 2.0f},
    [MV_CODEC_OPUS] = {"opus", "Opus", 1ull << 34, 48000, 960, 3.0f},
    [MV_CODEC_ULAW] = {"ulaw", "mu-law", 1ull << 2, 8000, 160, 0.0f},
    [MV_CODEC_ADPCM] = {"adpcm", "ADPCM", 1ull << 5, 8000, 160, 2.0f},
    [MV_CODEC_GSM] = {"gsm", "GSM", 1ull << 1, 8000, 160, 3.0f},
};

struct mv_codec {
    mv_codec_id_t id;
    g722_encode_state_t g722_enc;
    g722_decode_state_t g722_dec;
    mv_adpcm_t adpcm_enc, adpcm_dec;
    gsm gsm_enc, gsm_dec;
    OpusEncoder *opus_enc;
    OpusDecoder *opus_dec;
    int16_t last[MV_CODEC_MAX_FRAME]; /* for concealment */
    int lost;
};

const mv_codec_info_t *mv_codec_info(mv_codec_id_t id) {
    return (unsigned)id < MV_CODEC_COUNT ? &INFO[id] : NULL;
}

int mv_codec_by_key(const char *key, size_t len) {
    for (int i = 0; i < MV_CODEC_COUNT; i++)
        if (strlen(INFO[i].key) == len && memcmp(INFO[i].key, key, len) == 0) return i;
    return -1;
}

mv_codec_list_t mv_codec_list_parse(const char *text) {
    mv_codec_list_t l = {0, {0}};
    unsigned seen = 0;
    while (*text) {
        size_t n = strcspn(text, ",");
        int id = mv_codec_by_key(text, n);
        if (id >= 0 && !(seen & (1u << id))) {
            seen |= 1u << id;
            l.id[l.count++] = (uint8_t)id;
        }
        text += n;
        if (*text == ',') text++;
    }
    return l;
}

mv_codec_list_t mv_codec_list_default(void) {
    mv_codec_list_t l = {MV_CODEC_COUNT, {0}};
    for (int i = 0; i < MV_CODEC_COUNT; i++) l.id[i] = (uint8_t)i;
    return l;
}

uint32_t mv_codec_list_pack(const mv_codec_list_t *l) {
    uint32_t v = 0; /* four bits each, 0 = end */
    for (int i = 0; i < l->count; i++) v |= (uint32_t)(l->id[i] + 1) << (4 * i);
    return v;
}

mv_codec_list_t mv_codec_list_unpack(uint32_t v) {
    mv_codec_list_t l = {0, {0}};
    for (; l.count < MV_CODEC_COUNT && (v & 15) && (v & 15) <= MV_CODEC_COUNT; v >>= 4)
        l.id[l.count++] = (uint8_t)((v & 15) - 1);
    return l;
}

mv_codec_t *mv_codec_create(mv_codec_id_t id) {
    if (!mv_codec_info(id)) return NULL;
    mv_codec_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->id = id;
    int ok = 1;
    if (id == MV_CODEC_GSM) {
        c->gsm_enc = gsm_create();
        c->gsm_dec = gsm_create();
        ok = c->gsm_enc && c->gsm_dec;
    } else if (id == MV_CODEC_OPUS) {
        int e1 = 0, e2 = 0;
        c->opus_enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &e1);
        c->opus_dec = opus_decoder_create(48000, 1, &e2);
        ok = c->opus_enc && c->opus_dec && e1 == OPUS_OK && e2 == OPUS_OK;
    }
    if (!ok) {
        mv_codec_destroy(c);
        return NULL;
    }
    mv_codec_reset(c);
    return c;
}

void mv_codec_destroy(mv_codec_t *c) {
    if (!c) return;
    if (c->gsm_enc) gsm_destroy(c->gsm_enc);
    if (c->gsm_dec) gsm_destroy(c->gsm_dec);
    if (c->opus_enc) opus_encoder_destroy(c->opus_enc);
    if (c->opus_dec) opus_decoder_destroy(c->opus_dec);
    free(c);
}

void mv_codec_reset(mv_codec_t *c) {
    c->lost = 0;
    memset(c->last, 0, sizeof(c->last));
    switch (c->id) {
    case MV_CODEC_G722:
        g722_encode_init(&c->g722_enc, 64000, 0);
        g722_decode_init(&c->g722_dec, 64000, 0);
        break;
    case MV_CODEC_ADPCM:
        mv_adpcm_reset(&c->adpcm_enc);
        mv_adpcm_reset(&c->adpcm_dec);
        break;
    case MV_CODEC_GSM: {
        /* libgsm has no reset: recreate its state in place */
        gsm e = gsm_create(), d = gsm_create();
        if (e && d) {
            gsm_destroy(c->gsm_enc);
            gsm_destroy(c->gsm_dec);
            c->gsm_enc = e;
            c->gsm_dec = d;
        } else {
            if (e) gsm_destroy(e);
            if (d) gsm_destroy(d);
        }
        break;
    }
    case MV_CODEC_OPUS:
        opus_encoder_ctl(c->opus_enc, OPUS_RESET_STATE);
        opus_encoder_ctl(c->opus_enc, OPUS_SET_BITRATE(OPUS_BITRATE));
        opus_encoder_ctl(c->opus_enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        opus_encoder_ctl(c->opus_enc, OPUS_SET_COMPLEXITY(5));
        opus_decoder_ctl(c->opus_dec, OPUS_RESET_STATE);
        break;
    default:
        break;
    }
}

size_t mv_codec_encode(mv_codec_t *c, const int16_t *pcm, uint8_t *out, size_t cap) {
    int n = INFO[c->id].frame;
    switch (c->id) {
    case MV_CODEC_SLIN16:
        /* chan_iax2 byte-swaps 8 kHz linear only: slin16 travels in the node's
         * own (little-endian) order. Confirmed against a real node. */
        if (cap < (size_t)n * 2) return 0;
        for (int i = 0; i < n; i++) {
            uint16_t u = (uint16_t)pcm[i];
            out[2 * i] = (uint8_t)u;
            out[2 * i + 1] = (uint8_t)(u >> 8);
        }
        return (size_t)n * 2;
    case MV_CODEC_G722:
        if (cap < (size_t)n / 2) return 0;
        return (size_t)g722_encode(&c->g722_enc, out, pcm, n);
    case MV_CODEC_OPUS: {
        int got = opus_encode(c->opus_enc, pcm, n, out, (opus_int32)cap);
        return got > 0 ? (size_t)got : 0;
    }
    case MV_CODEC_ULAW:
        if (cap < (size_t)n) return 0;
        for (int i = 0; i < n; i++) out[i] = mv_ulaw_encode(pcm[i]);
        return (size_t)n;
    case MV_CODEC_ADPCM:
        if (cap < (size_t)n / 2) return 0;
        mv_adpcm_encode(&c->adpcm_enc, pcm, (size_t)n, out);
        return (size_t)n / 2;
    case MV_CODEC_GSM: {
        if (cap < sizeof(gsm_frame)) return 0;
        gsm_signal in[160];
        memcpy(in, pcm, sizeof(in));
        gsm_encode(c->gsm_enc, in, out);
        return sizeof(gsm_frame);
    }
    default:
        return 0;
    }
}

size_t mv_codec_decode(mv_codec_t *c, const uint8_t *data, size_t len, int16_t *pcm,
                       size_t cap) {
    size_t out = 0;
    switch (c->id) {
    case MV_CODEC_SLIN16:
        out = len / 2;
        if (out > cap) out = cap;
        for (size_t i = 0; i < out; i++)
            pcm[i] = (int16_t)(uint16_t)(data[2 * i] | (data[2 * i + 1] << 8));
        break;
    case MV_CODEC_G722:
        if (len > cap / 2) len = cap / 2;
        out = (size_t)g722_decode(&c->g722_dec, pcm, data, (int)len);
        break;
    case MV_CODEC_OPUS: {
        int got = len ? opus_decode(c->opus_dec, data, (opus_int32)len, pcm, (int)cap, 0) : 0;
        out = got > 0 ? (size_t)got : 0;
        break;
    }
    case MV_CODEC_ULAW:
        out = len < cap ? len : cap;
        for (size_t i = 0; i < out; i++) pcm[i] = mv_ulaw_decode(data[i]);
        break;
    case MV_CODEC_ADPCM:
        if (len > cap / 2) len = cap / 2;
        mv_adpcm_decode(&c->adpcm_dec, data, len, pcm);
        out = len * 2;
        break;
    case MV_CODEC_GSM:
        for (size_t at = 0; at + sizeof(gsm_frame) <= len && out + 160 <= cap;
             at += sizeof(gsm_frame)) {
            gsm_frame f;
            gsm_signal s[160];
            memcpy(f, data + at, sizeof(f));
            if (gsm_decode(c->gsm_dec, f, s) != 0) break;
            memcpy(pcm + out, s, sizeof(s));
            out += 160;
        }
        break;
    default:
        break;
    }
    if (out) {
        size_t frame = (size_t)INFO[c->id].frame;
        size_t keep = out < frame ? out : frame;
        memcpy(c->last, pcm + out - keep, keep * sizeof(int16_t));
        c->lost = 0;
    }
    return out;
}

int mv_codec_duration_ms(mv_codec_id_t id, const uint8_t *data, size_t len) {
    static const size_t BYTES[MV_CODEC_COUNT] = {
        [MV_CODEC_SLIN16] = 640, [MV_CODEC_G722] = 160, [MV_CODEC_OPUS] = 0,
        [MV_CODEC_ULAW] = 160,   [MV_CODEC_ADPCM] = 80, [MV_CODEC_GSM] = 33};
    if (!mv_codec_info(id) || !len || len > MV_CODEC_MAX_PAYLOAD) return 0;
    int ms;
    if (id == MV_CODEC_OPUS) {
        int samples = opus_packet_get_nb_samples(data, (opus_int32)len, 48000);
        ms = samples > 0 ? samples / 48 : 0;
    } else {
        ms = (int)(len * 20 / BYTES[id]);
    }
    return ms >= 1 && ms <= 120 ? ms : 0;
}

size_t mv_codec_conceal(mv_codec_t *c, int16_t *pcm, size_t cap) {
    size_t n = (size_t)INFO[c->id].frame;
    if (n > cap) return 0;
    c->lost++;
    if (c->id == MV_CODEC_OPUS) {
        int got = opus_decode(c->opus_dec, NULL, 0, pcm, (int)n, 0);
        if (got == (int)n) return n;
    }
    /* repeat the last frame, fading to silence */
    float from = 1.0f;
    for (int i = 1; i < c->lost; i++) from *= CONCEAL_FADE;
    float to = from * CONCEAL_FADE;
    if (c->lost > CONCEAL_FRAMES) from = to = 0.0f;
    else if (c->lost == CONCEAL_FRAMES) to = 0.0f;
    for (size_t i = 0; i < n; i++) {
        float g = from + (to - from) * (float)i / (float)n;
        pcm[i] = (int16_t)((float)c->last[i] * g);
    }
    return n;
}
