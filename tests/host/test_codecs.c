/* Round trips through all six codecs. Interoperability with a real node is
 * covered by tests/net. */
#include "adpcm.h"
#include "check.h"
#include "codec.h"
#include "limiter.h"
#include "resample.h"
#include "ulaw.h"

#include <math.h>

#define FRAMES 100

static double amplitude(const int16_t *x, size_t n, double hz, int rate) {
    double re = 0, im = 0;
    for (size_t i = 0; i < n; i++) {
        re += x[i] * cos(2 * M_PI * hz * (double)i / rate);
        im += x[i] * sin(2 * M_PI * hz * (double)i / rate);
    }
    return 2 * sqrt(re * re + im * im) / (double)n;
}

static int16_t in[48000 * 3], out[48000 * 3];

typedef struct {
    double phase;
    float last, high;
    uint32_t seed;
} speech_t;

/* Loud 48 kHz test signals: voiced harmonics, bursts of hiss, a swept tone. */
static void speech(speech_t *s, int kind, int at, float *out48, int n) {
    for (int i = 0; i < n; i++) {
        double t = (at + i) / 48000.0;
        float v = 0;
        if (kind == 0) {
            double f0 = 110 + 60 * sin(2 * M_PI * 0.7 * t);
            s->phase += 2 * M_PI * f0 / 48000;
            double formant = 500 + 300 * sin(2 * M_PI * 2.1 * t);
            for (int h = 1; h <= 25; h++)
                v += (float)(sin(h * s->phase) / (1 + fabs(h * f0 - formant) / 250.0));
            v *= (float)(0.5 + 0.5 * fabs(sin(2 * M_PI * 3.3 * t))) * 0.8f;
        } else if (kind == 1) {
            s->phase += 2 * M_PI * 140 / 48000;
            for (int h = 1; h <= 20; h++) v += (float)(sin(h * s->phase) / h);
            s->seed = s->seed * 1103515245u + 12345u;
            float noise = (float)((int)(s->seed >> 16) - 32768) / 32768.0f;
            s->high = 0.9f * (s->high + noise - s->last);
            s->last = noise;
            if (fmod(t, 0.4) > 0.28) v = s->high * 2.5f;
        } else {
            double f = 150 + fmod(t * 400, 3300);
            s->phase += 2 * M_PI * f / 48000;
            v = (float)sin(s->phase) * 1.5f;
        }
        out48[i] = v * 40000.0f;
    }
}

/* Encode and decode two seconds; returns samples decoded. */
static size_t trip(mv_codec_t *c, const mv_codec_info_t *info, size_t *bytes) {
    size_t done = 0;
    *bytes = 0;
    mv_codec_reset(c);
    for (int f = 0; f < FRAMES; f++) {
        uint8_t p[MV_CODEC_MAX_PAYLOAD];
        size_t n = mv_codec_encode(c, in + f * info->frame, p, sizeof(p));
        CHECK(n > 0);
        *bytes += n;
        size_t got = mv_codec_decode(c, p, n, out + done, MV_CODEC_MAX_FRAME);
        CHECK(got == (size_t)info->frame);
        done += got;
    }
    return done;
}

int main(void) {
    static const size_t BYTES[MV_CODEC_COUNT] = {
        [MV_CODEC_SLIN16] = 640, [MV_CODEC_G722] = 160, [MV_CODEC_OPUS] = 0,
        [MV_CODEC_ULAW] = 160,   [MV_CODEC_ADPCM] = 80, [MV_CODEC_GSM] = 33};

    for (int id = 0; id < MV_CODEC_COUNT; id++) {
        const mv_codec_info_t *info = mv_codec_info((mv_codec_id_t)id);
        mv_codec_t *c = mv_codec_create((mv_codec_id_t)id);
        CHECK(c && info->frame * 50 == info->rate);

        double tones[2] = {800, 6000};
        for (int t = 0; t < 2; t++) {
            double hz = tones[t];
            if (hz * 2 >= info->rate) continue;
            for (int i = 0; i < FRAMES * info->frame; i++)
                in[i] = (int16_t)(8000 * sin(2 * M_PI * hz * i / info->rate));
            size_t bytes, n = trip(c, info, &bytes);
            if (BYTES[id]) CHECK(bytes == BYTES[id] * FRAMES);
            else CHECK(bytes > 30 * FRAMES && bytes < 200 * FRAMES); /* ~32 kbit/s */
            double a = amplitude(out + n / 2, n / 2, hz, info->rate);
            printf("%-7s %5.0f Hz: %6.1f dB, %zu bytes per frame\n", info->key, hz,
                   20 * log10(a / 8000), bytes / FRAMES);
            /* the tone survives, within the codec's limits */
            double floor_db = hz > 4000 ? -6 : -2;
            CHECK(20 * log10(a / 8000) > floor_db && 20 * log10(a / 8000) < 1.5);
        }

        uint8_t one[MV_CODEC_MAX_PAYLOAD];
        size_t one_len = mv_codec_encode(c, in, one, sizeof(one));
        CHECK(mv_codec_duration_ms((mv_codec_id_t)id, one, one_len) == 20);
        CHECK(mv_codec_duration_ms((mv_codec_id_t)id, one, 0) == 0);

        /* concealment: first repeats, then fades to silence */
        int16_t pcm[MV_CODEC_MAX_FRAME];
        double first = 0, sixth = 0;
        for (int k = 0; k < 6; k++) {
            CHECK(mv_codec_conceal(c, pcm, MV_CODEC_MAX_FRAME) == (size_t)info->frame);
            double e = 0;
            for (int i = 0; i < info->frame; i++) e += (double)pcm[i] * pcm[i];
            if (k == 0) first = e;
            if (k == 5) sixth = e;
        }
        CHECK(first > 0 && sixth < first / 4);

        /* hostile payloads: no overruns (ASan) */
        uint32_t seed = 3;
        for (int r = 0; r < 3000; r++) {
            size_t len = (seed >> 7) % 1400;
            uint8_t *junk = malloc(len ? len : 1);
            for (size_t i = 0; i < len; i++) {
                seed = seed * 1103515245u + 12345u;
                junk[i] = (uint8_t)(seed >> 16);
            }
            seed = seed * 1103515245u + 12345u;
            int16_t *exact = malloc(MV_CODEC_MAX_FRAME * sizeof(int16_t));
            size_t got = mv_codec_decode(c, junk, len, exact, MV_CODEC_MAX_FRAME);
            CHECK(got <= MV_CODEC_MAX_FRAME);
            free(exact);
            free(junk);
        }
        uint8_t tiny[1];
        CHECK(mv_codec_encode(c, in, tiny, 0) == 0);
        mv_codec_destroy(c);
    }

    /* The headroom margins, with synthetic signals driven into the limiter. For
     * the waveform codecs 99 in 100 decoded frames stay at or below -5 dBFS.
     * Opus and GSM remodel the waveform: GSM holds on the voiced signal, Opus
     * does not on either (it does on speech, see docs/PHASE2-RESULTS.md), so
     * their figures here are only printed (see codec.h). */
    for (int id = 0; id < MV_CODEC_COUNT; id++) {
        const mv_codec_info_t *info = mv_codec_info((mv_codec_id_t)id);
        mv_codec_t *c = mv_codec_create((mv_codec_id_t)id);
        double limit = 32768.0 * pow(10.0, (-5.0 - info->headroom_db) / 20.0);
        int ceiling = id == MV_CODEC_ULAW ? mv_ulaw_level_at_or_below(limit) : (int)limit;
        double top = 32768.0 * pow(10.0, -5.0 / 20.0);
        int worst = 0;
        for (int kind = 0; kind < 2; kind++) {
            int frames = 0, over = 0;
            mv_resampler_t *r = NULL;
            if (info->rate != 48000) {
                r = mv_resampler_create(48000, info->rate, info->rate * 0.45, info->rate * 0.5);
                CHECK(r);
            }
            mv_limiter_t lim;
            mv_limiter_init(&lim, (float)ceiling, info->rate);
            mv_codec_reset(c);
            speech_t sp = {0, 0, 0, 5};
            static float pending[4096];
            int fill = 0;
            for (int block = 0; block < 50 * 20; block++) { /* 20 s */
                float src[960], x[962];
                speech(&sp, kind, block * 960, src, 960);
                size_t n = 960;
                if (r) n = mv_resampler_process(r, src, 960, x);
                else memcpy(x, src, sizeof(src));
                mv_limiter_process(&lim, x, x, n);
                memcpy(pending + fill, x, n * sizeof(float));
                fill += (int)n;
                while (fill >= info->frame) {
                    int16_t pcm[960], back[960];
                    uint8_t p[MV_CODEC_MAX_PAYLOAD];
                    for (int i = 0; i < info->frame; i++) pcm[i] = (int16_t)lrintf(pending[i]);
                    fill -= info->frame;
                    memmove(pending, pending + info->frame, (size_t)fill * sizeof(float));
                    size_t len = mv_codec_encode(c, pcm, p, sizeof(p));
                    size_t got = mv_codec_decode(c, p, len, back, 960);
                    int peak = 0;
                    for (size_t i = 0; i < got; i++)
                        if (abs(back[i]) > peak) peak = abs(back[i]);
                    if (peak > worst) worst = peak;
                    frames++;
                    over += peak > top;
                }
            }
            mv_resampler_destroy(r);
            int asserted = id != MV_CODEC_OPUS && !(id == MV_CODEC_GSM && kind == 1);
            CHECK(frames > 900);
            if (asserted) CHECK(over * 100 <= frames);
            else printf("%-7s signal %d: %d of %d frames above -5 dBFS\n", info->key, kind,
                        over, frames);
        }
        printf("%-7s worst decoded peak %+.2f dB relative to -5 dBFS\n", info->key,
               20 * log10(worst / top));
        mv_codec_destroy(c);
    }

    /* ADPCM must match the node's variant exactly, or the two drift apart:
     * an extra unit when the step is odd and bit 1 of the code is set, and a
     * symmetric clamp. */
    mv_adpcm_t a = {0, 1}; /* step 17 */
    uint8_t code = 0x20;   /* first nibble 2, second 0 */
    int16_t two[2];
    mv_adpcm_decode(&a, &code, 1, two);
    CHECK(two[0] == (17 / 8 + 17 / 2 + 1) * 16);
    mv_adpcm_reset(&a);
    uint8_t down[64], up[64];
    memset(down, 0xFF, sizeof(down));
    memset(up, 0x77, sizeof(up));
    int16_t wave[128];
    mv_adpcm_decode(&a, down, sizeof(down), wave);
    CHECK(wave[127] == -2047 * 16);
    mv_adpcm_decode(&a, up, sizeof(up), wave);
    CHECK(wave[127] == 2047 * 16);

    /* lists */
    mv_codec_list_t l = mv_codec_list_parse("ulaw,g722,nope,ulaw,,gsm");
    CHECK(l.count == 3 && l.id[0] == MV_CODEC_ULAW && l.id[1] == MV_CODEC_G722 &&
          l.id[2] == MV_CODEC_GSM);
    mv_codec_list_t u = mv_codec_list_unpack(mv_codec_list_pack(&l));
    CHECK(u.count == 3 && memcmp(u.id, l.id, 3) == 0);
    mv_codec_list_t d = mv_codec_list_default();
    u = mv_codec_list_unpack(mv_codec_list_pack(&d));
    CHECK(u.count == 3 && u.id[0] == MV_CODEC_ULAW && u.id[1] == MV_CODEC_ADPCM &&
          u.id[2] == MV_CODEC_GSM);
    CHECK(mv_codec_list_parse("").count == 0 && mv_codec_list_unpack(0xFFFFFFFF).count == 0);
    puts("ok");
    return 0;
}
