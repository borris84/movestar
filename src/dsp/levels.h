/* Level metering and the mic-monitor safety gate. Pure functions: no I/O, no
 * allocation, safe on the audio callback. */
#ifndef MV_LEVELS_H
#define MV_LEVELS_H

#include <stdint.h>

typedef struct {
    uint64_t sum_sq_l, sum_sq_r, sum_sq_diff;
    uint32_t peak_l, peak_r;
    uint32_t frames;
} mv_level_acc_t;

typedef struct {
    uint32_t peak_l, peak_r;      /* 0..32768 */
    uint32_t ms_l, ms_r, ms_diff; /* mean square; ms_diff is of (L-R)/2 */
} mv_level_t;

void mv_level_reset(mv_level_acc_t *acc);
void mv_level_add(mv_level_acc_t *acc, const int16_t *interleaved_lr, int frames);
mv_level_t mv_level_result(const mv_level_acc_t *acc);

/* Hundredths of a dB relative to full scale; MV_DB_FLOOR for silence. */
#define MV_DB_FLOOR (-12000)
int mv_db_centi_peak(uint32_t peak);
int mv_db_centi_ms(uint32_t mean_square);

/* The monitor may be heard only if it was switched on and the host has
 * reported, freshly and without a break for the settle time, that the built-in
 * speaker is NOT in use. It closes at once; it reopens only after settling,
 * because the jack report flickers while a plug is moving. */
#define MV_HOST_STATE_MAX_AGE_FRAMES 22050 /* 500 ms at 44.1 kHz */
#define MV_HEADPHONE_SETTLE_FRAMES 33075   /* 750 ms */

/* Call once per block; returns the new run of "headphones in" frames. */
uint32_t mv_headphones_run(uint32_t previous, int speaker_active,
                           uint32_t host_state_age_frames, int frames);
int mv_monitor_gate_open(int monitor_on, uint32_t headphones_run_frames);

#endif
