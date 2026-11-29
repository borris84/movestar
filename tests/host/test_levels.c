#include "check.h"
#include "levels.h"

int main(void) {
    int16_t buf[2 * 128];
    mv_level_acc_t acc;

    mv_level_reset(&acc);
    mv_level_t r = mv_level_result(&acc);
    CHECK(r.peak_l == 0 && r.ms_l == 0);
    CHECK(mv_db_centi_peak(0) == MV_DB_FLOOR && mv_db_centi_ms(0) == MV_DB_FLOOR);

    /* left at half scale, right silent: -6.02 dB, and all of it is difference */
    for (int i = 0; i < 128; i++) {
        buf[2 * i] = (i & 1) ? 16384 : -16384;
        buf[2 * i + 1] = 0;
    }
    mv_level_add(&acc, buf, 128);
    r = mv_level_result(&acc);
    CHECK(r.peak_l == 16384 && r.peak_r == 0);
    CHECK(mv_db_centi_peak(r.peak_l) == -602);
    CHECK(mv_db_centi_ms(r.ms_l) == -602);
    CHECK(mv_db_centi_ms(r.ms_diff) == -1204);

    /* identical channels have no difference signal */
    mv_level_reset(&acc);
    for (int i = 0; i < 128; i++) buf[2 * i] = buf[2 * i + 1] = -32768;
    mv_level_add(&acc, buf, 128);
    r = mv_level_result(&acc);
    CHECK(r.peak_l == 32768 && r.peak_r == 32768 && r.ms_diff == 0);
    CHECK(mv_db_centi_peak(r.peak_l) == 0 && mv_db_centi_ms(r.ms_l) == 0);

    /* long accumulation at full scale must not overflow */
    for (int i = 0; i < 100000; i++) mv_level_add(&acc, buf, 128);
    CHECK(mv_db_centi_ms(mv_level_result(&acc).ms_l) == 0);

    /* gate: open only when on, after a settled run of fresh "speaker off" */
    uint32_t run = 0;
    for (int i = 0; i < MV_HEADPHONE_SETTLE_FRAMES / 128; i++)
        run = mv_headphones_run(run, 0, 0, 128);
    CHECK(!mv_monitor_gate_open(1, run));
    run = mv_headphones_run(run, 0, MV_HOST_STATE_MAX_AGE_FRAMES, 128);
    CHECK(mv_monitor_gate_open(1, run));
    CHECK(!mv_monitor_gate_open(0, run));
    CHECK(mv_headphones_run(run, 1, 0, 128) == 0);
    CHECK(mv_headphones_run(run, 0, MV_HOST_STATE_MAX_AGE_FRAMES + 1, 128) == 0);
    CHECK(mv_headphones_run(UINT32_C(33075), 0, 0, 128) == MV_HEADPHONE_SETTLE_FRAMES);

    puts("ok");
    return 0;
}
