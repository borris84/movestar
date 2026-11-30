/* The optional processing: what each stage does to test signals. */
#include "chain.h"
#include "check.h"

#include <math.h>

#define N (48000 * 6)
static float x[N], y[N];
static unsigned seed = 7;

static float noise(void) {
    seed = seed * 1103515245u + 12345u;
    return (float)((int)(seed >> 16) - 32768) / 32768.0f;
}

static void tone(double hz, double amp) {
    for (int i = 0; i < N; i++) x[i] = (float)(amp * sin(2 * M_PI * hz * i / 48000.0));
}

static double rms_db(const float *s, int from, int to) {
    double e = 0;
    for (int i = from; i < to; i++) e += (double)s[i] * s[i];
    return 10 * log10(e / (to - from) / (32768.0 * 32768.0) + 1e-20);
}

static float peak(const float *s, int from, int to) {
    float p = 0;
    for (int i = from; i < to; i++)
        if (fabsf(s[i]) > p) p = fabsf(s[i]);
    return p;
}

/* Run x through the chain into y, in the odd block sizes the engine uses. */
static void run(mv_chain_t *c, const mv_chain_cfg_t *cfg) {
    mv_chain_configure(c, cfg);
    mv_chain_restart(c);
    memcpy(y, x, sizeof(x));
    for (int at = 0, k = 0; at < N; k++) {
        int n = 1 + (k * 37) % 240;
        if (n > N - at) n = N - at;
        mv_chain_process(c, y + at, (size_t)n);
        at += n;
    }
}

/* Change in level of a tone, once settled. */
static double response(mv_chain_t *c, const mv_chain_cfg_t *cfg, double hz) {
    tone(hz, 1000);
    run(c, cfg);
    return rms_db(y, 48000, N) - rms_db(x, 48000, N);
}

#define NEAR(a, b, tol) CHECK(fabs((a) - (b)) <= (tol))

int main(void) {
    mv_proc_cfg_t d;
    mv_proc_defaults(&d);
    CHECK(!d.tx.denoise && !d.tx.eq_on && !d.tx.comp_on && !d.rx.agc_on && !d.rx.limit_on);
    CHECK(!d.sidetone_on && d.duck_on_tx);
    mv_chain_t *c = mv_chain_create();
    CHECK(c);

    /* everything off: bit exact, no delay */
    tone(700, 12000);
    run(c, &d.tx);
    CHECK(memcmp(x, y, sizeof(x)) == 0 && mv_chain_latency(c) == 0);

    /* gain */
    mv_chain_cfg_t k = d.tx;
    k.gain_db = 6;
    NEAR(response(c, &k, 700), 6.0, 0.05);
    k.gain_db = -12;
    NEAR(response(c, &k, 700), -12.0, 0.05);

    /* equaliser: shelves and peak where they are set, little elsewhere */
    k = d.tx;
    k.eq_on = 1;
    NEAR(response(c, &k, 700), 0.0, 0.01); /* flat */
    k.low = (mv_band_t){200, 9, 0.7f};
    NEAR(response(c, &k, 40), 9.0, 0.5);
    NEAR(response(c, &k, 200), 4.5, 0.5);
    NEAR(response(c, &k, 2000), 0.0, 0.3);
    k = d.tx;
    k.eq_on = 1;
    k.mid = (mv_band_t){1000, -10, 2};
    NEAR(response(c, &k, 1000), -10.0, 0.1);
    NEAR(response(c, &k, 100), 0.0, 0.3);
    NEAR(response(c, &k, 8000), 0.0, 0.3);
    k = d.tx;
    k.eq_on = 1;
    k.high = (mv_band_t){3000, 8, 0.7f};
    NEAR(response(c, &k, 12000), 8.0, 0.5);
    NEAR(response(c, &k, 3000), 4.0, 0.5);
    NEAR(response(c, &k, 200), 0.0, 0.3);
    k.eq_on = 0; /* switched off means no effect */
    NEAR(response(c, &k, 12000), 0.0, 0.01);

    /* compressor: the static curve, from the level of a steady square wave */
    k = d.tx;
    k.comp_on = 1;
    k.threshold_db = -30;
    k.ratio = 4;
    k.attack_ms = 5;
    k.release_ms = 100;
    const double levels[] = {-45, -33, -20, -6};
    for (int i = 0; i < 4; i++) {
        float amp = (float)(32768 * pow(10, levels[i] / 20));
        for (int s = 0; s < N; s++) x[s] = (s / 24) % 2 ? amp : -amp;
        run(c, &k);
        double over = levels[i] + 30;
        double want = over >= 3 ? -over * 0.75 : over > -3 ? -(over + 3) * (over + 3) / 12 * 0.75 : 0;
        NEAR(rms_db(y, 48000, N) - levels[i], want, 0.1);
    }
    k.makeup_db = 10;
    float quiet = (float)(32768 * pow(10, -45.0 / 20));
    for (int s = 0; s < N; s++) x[s] = (s / 24) % 2 ? quiet : -quiet;
    run(c, &k);
    NEAR(rms_db(y, 48000, N), -35.0, 0.1);

    /* automatic gain: quiet and loud speech levels both end near the target;
     * near silence is not boosted */
    k = d.rx;
    k.agc_on = 1;
    k.agc_target_db = -18;
    k.agc_max_db = 20;
    tone(500, 32768 * pow(10, -34.0 / 20) * sqrt(2)); /* -34 dBFS RMS */
    run(c, &k);
    NEAR(rms_db(y, N - 48000, N), -18.0, 0.5);
    mv_chain_configure(c, &d.rx); /* off and on again forgets the old gain */
    tone(500, 32768 * pow(10, -6.0 / 20) * sqrt(2));
    run(c, &k);
    NEAR(rms_db(y, N - 48000, N), -18.0, 0.5);
    CHECK(rms_db(y, 24000, 48000) < -17); /* loud is brought down quickly */
    mv_chain_configure(c, &d.rx);
    tone(500, 32768 * pow(10, -48.0 / 20) * sqrt(2));
    run(c, &k);
    /* the largest boost; it rises slowly, so is a little short after 6 s */
    NEAR(rms_db(y, N - 48000, N), -28.0, 0.8);
    mv_chain_configure(c, &d.rx);
    for (int i = 0; i < N; i++) x[i] = noise() * 40; /* about -63 dBFS */
    run(c, &k);
    NEAR(rms_db(y, N - 48000, N) - rms_db(x, N - 48000, N), 0.0, 0.3);

    /* the optional limiter */
    k = d.rx;
    k.limit_on = 1;
    k.limit_db = -6;
    k.gain_db = 20;
    tone(900, 30000);
    run(c, &k);
    CHECK(peak(y, 0, N) <= 32768 * pow(10, -6.0 / 20) + 0.01);
    CHECK(mv_chain_latency(c) == 96);

    /* noise removal: steady noise goes; the stated delay is the real one */
    k = d.tx;
    k.denoise = 1;
    for (int i = 0; i < N; i++) x[i] = noise() * 1500;
    run(c, &k);
    double removed = rms_db(x, 96000, N) - rms_db(y, 96000, N);
    printf("noise removal: steady white noise down %.1f dB\n", removed);
    CHECK(removed > 30);
    size_t lag = mv_chain_latency(c);
    CHECK(lag == 1440);
    memset(x, 0, sizeof(x));
    x[48000] = 20000;
    run(c, &k);
    int at = 0;
    for (int i = 1; i < N; i++)
        if (fabsf(y[i]) > fabsf(y[at])) at = i;
    printf("noise removal: delay %d samples\n", at - 48000);
    CHECK(at - 48000 == (int)lag);
    /* a restart lets nothing old through */
    for (int i = 0; i < N; i++) x[i] = (float)(8000 * sin(i * 0.1));
    run(c, &k);
    mv_chain_restart(c);
    memset(y, 0, sizeof(float) * 4800);
    mv_chain_process(c, y, 4800);
    CHECK(peak(y, 0, 4800) < 100);

    /* hostile input and every stage at once: finite, and the limiter holds */
    k = d.rx;
    k.denoise = k.agc_on = k.eq_on = k.comp_on = k.limit_on = 1;
    k.gain_db = 30;
    k.low.gain_db = k.mid.gain_db = k.high.gain_db = 15;
    k.makeup_db = 24;
    k.limit_db = -3;
    for (int i = 0; i < N; i++)
        x[i] = i % 997 == 0 ? NAN : i % 1009 == 0 ? INFINITY : (i / 100) % 2 ? 32767 : -32768;
    run(c, &k);
    for (int i = 0; i < N; i++) CHECK(isfinite(y[i]));
    CHECK(peak(y, 0, N) <= 32768 * pow(10, -3.0 / 20) + 0.01);
    mv_chain_destroy(c);

    /* settings text */
    const char *off = "0,0,0,120,0,1000,0,1,3000,0,0,-20,3,10,150,0,0,-18,20,0,-3";
    char text[512];
    mv_proc_cfg_t p;
    mv_proc_defaults(&p);
    snprintf(text, sizeof(text),
             "1,6,1,200,3,1500,-4,2.5,4000,5,1,-24,4,5,300,6,1,-18,20,1,-3|%s|1,-14|0", off);
    CHECK(mv_proc_parse(text, &p));
    CHECK(p.tx.denoise && p.tx.gain_db == 6 && p.tx.eq_on && p.tx.low.freq == 200);
    CHECK(p.tx.mid.q == 2.5f && p.tx.high.gain_db == 5 && p.tx.comp_on && p.tx.ratio == 4);
    CHECK(!p.tx.agc_on && !p.tx.limit_on); /* not offered for transmit */
    CHECK(p.sidetone_on && p.sidetone_db == -14 && !p.duck_on_tx);
    snprintf(text, sizeof(text),
             "%s|0,999,1,1,99,1e9,-99,0,nan,0,1,5,0,0,0,99,1,0,99,1,5|0,9|1", off);
    CHECK(mv_proc_parse(text, &p));
    CHECK(p.rx.gain_db == 30 && p.rx.low.freq == 40 && p.rx.low.gain_db == 15);
    CHECK(p.rx.mid.freq == 5000 && p.rx.mid.gain_db == -15 && p.rx.mid.q == 0.3f);
    CHECK(p.rx.high.freq == 800 && p.rx.threshold_db == 0 && p.rx.ratio == 1);
    CHECK(p.rx.attack_ms == 1 && p.rx.release_ms == 10 && p.rx.makeup_db == 24);
    CHECK(p.rx.agc_target_db == -6 && p.rx.agc_max_db == 30 && p.rx.limit_db == 0);
    CHECK(p.sidetone_db == 0);
    mv_proc_cfg_t before = p;
    const char *bad[] = {"", "1|2|3|4", "x", off};
    for (int i = 0; i < 4; i++) CHECK(!mv_proc_parse(bad[i], &p));
    snprintf(text, sizeof(text), "%s|%s|1,-10|1junk", off, off);
    CHECK(!mv_proc_parse(text, &p));
    CHECK(memcmp(&before, &p, sizeof(p)) == 0);
    puts("ok");
    return 0;
}
