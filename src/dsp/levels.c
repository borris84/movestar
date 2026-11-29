#include "levels.h"

#include <math.h>
#include <string.h>

void mv_level_reset(mv_level_acc_t *acc) { memset(acc, 0, sizeof(*acc)); }

void mv_level_add(mv_level_acc_t *acc, const int16_t *in, int frames) {
    for (int i = 0; i < frames; i++) {
        int32_t l = in[2 * i];
        int32_t r = in[2 * i + 1];
        int32_t d = (l - r) / 2;
        uint32_t al = (uint32_t)(l < 0 ? -l : l);
        uint32_t ar = (uint32_t)(r < 0 ? -r : r);
        if (al > acc->peak_l) acc->peak_l = al;
        if (ar > acc->peak_r) acc->peak_r = ar;
        acc->sum_sq_l += (uint64_t)((int64_t)l * l);
        acc->sum_sq_r += (uint64_t)((int64_t)r * r);
        acc->sum_sq_diff += (uint64_t)((int64_t)d * d);
    }
    acc->frames += (uint32_t)frames;
}

mv_level_t mv_level_result(const mv_level_acc_t *acc) {
    mv_level_t out = {0, 0, 0, 0, 0};
    if (acc->frames == 0) return out;
    out.peak_l = acc->peak_l;
    out.peak_r = acc->peak_r;
    out.ms_l = (uint32_t)(acc->sum_sq_l / acc->frames);
    out.ms_r = (uint32_t)(acc->sum_sq_r / acc->frames);
    out.ms_diff = (uint32_t)(acc->sum_sq_diff / acc->frames);
    return out;
}

int mv_db_centi_peak(uint32_t peak) {
    if (peak == 0) return MV_DB_FLOOR;
    return (int)lround(2000.0 * log10((double)peak / 32768.0));
}

int mv_db_centi_ms(uint32_t ms) {
    if (ms == 0) return MV_DB_FLOOR;
    return (int)lround(1000.0 * log10((double)ms / (32768.0 * 32768.0)));
}

uint32_t mv_headphones_run(uint32_t previous, int speaker_active, uint32_t age,
                           int frames) {
    if (speaker_active || age > MV_HOST_STATE_MAX_AGE_FRAMES) return 0;
    uint32_t run = previous + (uint32_t)frames;
    return run > MV_HEADPHONE_SETTLE_FRAMES ? MV_HEADPHONE_SETTLE_FRAMES : run;
}

int mv_monitor_gate_open(int monitor_on, uint32_t run) {
    return monitor_on && run >= MV_HEADPHONE_SETTLE_FRAMES;
}
