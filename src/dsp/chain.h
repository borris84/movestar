/* The optional audio processing, one chain per direction, at 48 kHz:
 *
 *   noise removal -> automatic gain -> gain -> 3-band EQ -> compressor -> limiter
 *
 * Automatic gain and this limiter belong to received audio only. The fixed
 * transmit limiter is separate (limiter.h) and is not part of these settings.
 *
 * Samples are floats on the 16-bit scale. mv_chain_create allocates; the other
 * functions do not block or allocate. */
#ifndef MV_CHAIN_H
#define MV_CHAIN_H

#include <stddef.h>

#define MV_CHAIN_RATE 48000
#define MV_CHAIN_FRAME 480 /* noise removal works on 10 ms at a time */

typedef struct {
    float freq, gain_db, q; /* q is used by the middle band only */
} mv_band_t;

typedef struct {
    int denoise;
    float gain_db;
    int eq_on;
    mv_band_t low, mid, high; /* low shelf, peak, high shelf */
    int comp_on;
    float threshold_db, ratio, attack_ms, release_ms, makeup_db;
    int agc_on;
    float agc_target_db, agc_max_db; /* wanted level (RMS), largest boost */
    int limit_on;
    float limit_db; /* ceiling */
} mv_chain_cfg_t;

typedef struct {
    mv_chain_cfg_t tx, rx;
    int sidetone_on;
    float sidetone_db;
    int duck_on_tx; /* silence the node while transmitting on the speaker */
} mv_proc_cfg_t;

/* Everything off, EQ flat. */
void mv_proc_defaults(mv_proc_cfg_t *p);

/* "tx|rx|sidetone,dB|duck", each chain the 21 numbers of mv_chain_cfg_t in
 * order, comma separated. Values outside their range are clamped; transmit has
 * no automatic gain or limiter setting. Returns 0, leaving *p alone, if the text
 * is not complete. */
int mv_proc_parse(const char *text, mv_proc_cfg_t *p);

typedef struct mv_chain mv_chain_t;

mv_chain_t *mv_chain_create(void);
void mv_chain_destroy(mv_chain_t *c);
/* Takes effect from the next sample. */
void mv_chain_configure(mv_chain_t *c, const mv_chain_cfg_t *cfg);
/* Forget past audio (a new over or call). What noise removal has learned about
 * the noise is kept. */
void mv_chain_restart(mv_chain_t *c);
/* In place, any length. */
void mv_chain_process(mv_chain_t *c, float *x, size_t n);
/* Samples by which the output lags the input with the present settings. */
size_t mv_chain_latency(const mv_chain_t *c);

#endif
