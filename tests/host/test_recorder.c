/* Recording: the three modes, the rolling buffer and replay, on synthetic
 * audio whose every sample can be predicted. */
#include "check.h"
#include "recorder.h"

#include <dirent.h>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

#define R MV_REC_RATE
#define MS(ms) ((int)((long long)(ms) * R / 1000))

static char root[256], out_dir[300], logs[20000];

static void keep_log(const char *msg) {
    if (strlen(logs) + strlen(msg) + 2 < sizeof(logs)) {
        strcat(logs, msg);
        strcat(logs, "\n");
    }
}

/* ---- the files written ---------------------------------------------------- */

static char names[64][256];
static int name_count;

static int by_name(const void *a, const void *b) { return strcmp(a, b); }

static int list(const char *ending) {
    name_count = 0;
    DIR *d = opendir(out_dir);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) && name_count < 64) {
        size_t n = strlen(e->d_name), k = strlen(ending);
        if (e->d_name[0] != '.' && n >= k && strcmp(e->d_name + n - k, ending) == 0)
            snprintf(names[name_count++], 256, "%s", e->d_name);
    }
    closedir(d);
    qsort(names, (size_t)name_count, 256, by_name);
    return name_count;
}

static void clear_files(void) {
    list("");
    for (int i = 0; i < name_count; i++) {
        char p[600];
        snprintf(p, sizeof(p), "%s/%s", out_dir, names[i]);
        unlink(p);
    }
}

static int16_t samples[R * 130];
static uint32_t rate_read; /* of the file last loaded */

static uint32_t get32(const unsigned char *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Check the header and load the samples; returns how many. */
static int load(const char *name) {
    char p[600];
    snprintf(p, sizeof(p), "%s/%s", out_dir, name);
    FILE *f = fopen(p, "rb");
    CHECK(f);
    unsigned char h[44];
    CHECK(fread(h, 1, 44, f) == 44);
    CHECK(memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WAVEfmt ", 8) == 0);
    CHECK(get32(h + 16) == 16 && h[20] == 1 && h[22] == 1 && h[34] == 16);
    rate_read = get32(h + 24);
    CHECK(get32(h + 28) == rate_read * 2 && h[32] == 2);
    CHECK(memcmp(h + 36, "data", 4) == 0);
    uint32_t bytes = get32(h + 40);
    CHECK(get32(h + 4) == bytes + 36);
    CHECK(bytes <= sizeof(samples));
    CHECK(fread(samples, 1, bytes, f) == bytes);
    CHECK(fgetc(f) == EOF);
    fclose(f);
    return (int)(bytes / 2);
}

static int count_of(int16_t v, int n) {
    int c = 0;
    for (int i = 0; i < n; i++) c += samples[i] == v;
    return c;
}

/* ---- feeding the recorder ------------------------------------------------- */

static uint32_t node = 506317, codec_rate = 8000;

/* Blocks of constant levels, so each side can be told apart in the files. */
static void feed(mv_recorder_t *r, int count, int rx, int tx, int flags) {
    int since = 0;
    for (int at = 0; at < count;) {
        mv_rec_block_t b;
        memset(&b, 0, sizeof(b));
        b.n = (uint16_t)(count - at < MV_REC_BLOCK ? count - at : MV_REC_BLOCK);
        for (int i = 0; i < b.n; i++) b.rx[i] = (int16_t)rx, b.tx[i] = (int16_t)tx;
        b.flags = (uint8_t)flags;
        b.node = flags & MV_REC_CONNECTED ? node : 0;
        b.rate = flags & MV_REC_CONNECTED ? codec_rate : 0;
        mv_recorder_block(r, &b);
        at += b.n;
        if (++since == 1000) since = 0, mv_recorder_run(r);
    }
    mv_recorder_run(r);
}

static void quiet(mv_recorder_t *r, int count) { feed(r, count, 0, 0, MV_REC_CONNECTED); }
static void hear(mv_recorder_t *r, int count, int level) {
    feed(r, count, level, 0, MV_REC_CONNECTED | MV_REC_RX);
}
static void talk(mv_recorder_t *r, int count, int level) {
    feed(r, count, 0, level, MV_REC_CONNECTED | MV_REC_TX);
}

static mv_rec_status_t status(mv_recorder_t *r) {
    mv_rec_status_t s;
    mv_recorder_status(r, &s);
    return s;
}

static mv_recorder_t *make(mv_rec_cfg_t cfg) {
    mv_rec_options_t opt = {.free_floor = 1, .manual = 1};
    mv_recorder_t *r = mv_recorder_create(out_dir, root, &opt, keep_log);
    CHECK(r);
    CHECK(mv_recorder_configure(r, &cfg));
    mv_recorder_run(r);
    return r;
}

static mv_rec_cfg_t config(int mode) {
    mv_rec_cfg_t c;
    mv_rec_defaults(&c);
    c.mode = mode;
    c.capture_min = 1;
    c.full_rate = 1; /* most tests count samples at the rate they feed */
    return c;
}

static void record(mv_recorder_t *r, int on) {
    mv_recorder_record(r, on);
    mv_recorder_run(r);
}

/* ---- tests ---------------------------------------------------------------- */

static void continuous(void) {
    clear_files();
    mv_recorder_t *r = make(config(MV_REC_CONTINUOUS));
    hear(r, MS(100), 999); /* before the recording: not in it */
    CHECK(status(r).recording == 0);
    record(r, 1);
    CHECK(status(r).recording == 1 && status(r).result == MV_REC_EV_STARTED);
    unsigned event = status(r).event;
    quiet(r, R);
    hear(r, R, 1000);
    talk(r, R, 200);
    feed(r, R, 30000, 10000, MV_REC_CONNECTED | MV_REC_RX | MV_REC_TX); /* clips */
    CHECK(status(r).seconds == 4);
    record(r, 0);
    mv_rec_status_t s = status(r);
    CHECK(!s.recording && s.result == MV_REC_EV_STOPPED && s.event == event + 1);
    CHECK(s.result_seconds == 4 && s.result_files == 1);
    CHECK(list(".wav") == 1);
    /* UTC date and time, node and its call sign */
    CHECK(strlen(names[0]) == strlen("20261129-143502Z_506317_N0CALL.wav"));
    CHECK(strstr(names[0], "Z_506317_N0CALL.wav"));
    CHECK(load(names[0]) == 4 * R && rate_read == R);
    CHECK(samples[0] == 0 && samples[R] == 1000 && samples[2 * R] == 200);
    CHECK(samples[3 * R] == 32767);
    CHECK(count_of(999, 4 * R) == 0 && count_of(1000, 4 * R) == R);
    mv_recorder_destroy(r);

    /* incoming only */
    clear_files();
    mv_rec_cfg_t c = config(MV_REC_CONTINUOUS);
    c.outgoing = 0;
    r = make(c);
    record(r, 1);
    feed(r, R, 500, 200, MV_REC_CONNECTED | MV_REC_RX | MV_REC_TX);
    record(r, 0);
    CHECK(list(".wav") == 1 && load(names[0]) == R);
    CHECK(count_of(500, R) == R);
    CHECK(list(".txt") == 0);
    mv_recorder_destroy(r);

    /* begun before connecting: the file is made, and named, at the connection */
    clear_files();
    c = config(MV_REC_CONTINUOUS);
    c.time_log = 1;
    r = make(c);
    record(r, 1);
    feed(r, R, 0, 0, 0);
    CHECK(list(".wav") == 0 && list(".txt") == 0);
    hear(r, R, 40);
    CHECK(list(".wav") == 1 && strstr(names[0], "Z_506317_N0CALL.wav"));
    CHECK(list(".txt") == 1 && strstr(names[0], "Z_506317_N0CALL.txt"));
    record(r, 0);
    CHECK(load((list(".wav"), names[0])) == R);
    /* a node the directory does not know */
    clear_files();
    node = 2999;
    record(r, 1);
    hear(r, R, 40);
    record(r, 0);
    CHECK(list(".wav") == 1 && strstr(names[0], "Z_2999.wav"));
    node = 506317;
    mv_recorder_destroy(r);
}

static void compressed(void) {
    clear_files();
    mv_rec_cfg_t c = config(MV_REC_COMPRESSED);
    c.pause_ms = 500;
    c.time_log = 1;
    mv_recorder_t *r = make(c);
    record(r, 1);
    quiet(r, 3 * R); /* nothing before the first transmission */
    CHECK(list(".wav") == 0);
    hear(r, R, 1000);
    quiet(r, 5 * R);
    talk(r, R, 200);
    quiet(r, MS(300)); /* a gap shorter than the pause stays as it was */
    hear(r, R, 3000);
    quiet(r, 8 * R);
    record(r, 0);
    CHECK(list(".wav") == 1);
    int n = load(names[0]);
    /* a moment before the first, the pause, the short gap and the tail */
    int expect = MS(100) + R + MS(500) + R + MS(300) + R + MS(150);
    CHECK(abs(n - expect) <= 4 * MV_REC_BLOCK);
    CHECK(count_of(1000, n) == R && count_of(200, n) == R && count_of(3000, n) == R);
    /* the second transmission follows the first after the pause */
    CHECK(samples[0] == 0 && samples[MS(100) + 5] == 1000);
    CHECK(samples[MS(100) + R - 1] == 1000 && samples[MS(100) + R] == 0);
    int second = 0;
    while (samples[second] != 200) second++;
    CHECK(abs(second - (MS(100) + R + MS(500))) <= 3 * MV_REC_BLOCK);
    CHECK(list(".txt") == 1);
    char p[600], text[600] = "";
    snprintf(p, sizeof(p), "%s/%s", out_dir, names[0]);
    FILE *f = fopen(p, "r");
    CHECK(f);
    CHECK(fread(text, 1, sizeof(text) - 1, f) > 0);
    fclose(f);
    CHECK(strncmp(text, "position\ttime (UTC)\twho\n0:00:00.1\t", 34) == 0);
    CHECK(strstr(text, "\treceived from 506317\n0:00:01.6\t"));
    CHECK(strstr(text, "\ttransmitted to 506317\n"));
    int lines = 0;
    for (const char *q = text; *q; q++) lines += *q == '\n';
    CHECK(lines == 4);
    mv_recorder_destroy(r);

    /* no pause asked for: only the tail remains */
    clear_files();
    c.pause_ms = 0;
    c.time_log = 0;
    r = make(c);
    record(r, 1);
    hear(r, R, 1000);
    quiet(r, 5 * R);
    hear(r, R, 3000);
    record(r, 0);
    CHECK(list(".wav") == 1);
    n = load(names[0]);
    CHECK(abs(n - (2 * R + MS(250))) <= 3 * MV_REC_BLOCK);
    mv_recorder_destroy(r);

    /* a node that stays keyed with nothing to say is a gap like any other; a
     * pause for breath is not */
    clear_files();
    c.pause_ms = 500;
    r = make(c);
    record(r, 1);
    hear(r, R, 1000);
    hear(r, R, 0); /* breath */
    hear(r, R, 1000);
    hear(r, 6 * R, 0); /* hang time */
    hear(r, R, 3000);
    hear(r, 6 * R, 0);
    record(r, 0);
    CHECK(list(".wav") == 1);
    n = load(names[0]);
    CHECK(abs(n - (3 * R + MS(500) + R + MS(150))) <= 4 * MV_REC_BLOCK);
    mv_recorder_destroy(r);

    /* a pause longer than the node's silence is kept up to its length */
    clear_files();
    c.pause_ms = 2000;
    r = make(c);
    record(r, 1);
    hear(r, R, 1000);
    quiet(r, MS(1700));
    hear(r, R, 3000);
    quiet(r, 5 * R);
    hear(r, R, 3000);
    record(r, 0);
    CHECK(list(".wav") == 1);
    n = load(names[0]);
    CHECK(abs(n - (R + MS(1700) + R + MS(2000) + R)) <= 5 * MV_REC_BLOCK);
    mv_recorder_destroy(r);
    c.pause_ms = 0;

    /* nothing heard: no file, and it says so */
    clear_files();
    r = make(c);
    record(r, 1);
    quiet(r, R);
    record(r, 0);
    CHECK(list(".wav") == 0);
    CHECK(status(r).result == MV_REC_EV_STOPPED && status(r).result_files == 0 &&
          status(r).result_seconds == 0);
    mv_recorder_destroy(r);
}

static void per_over(void) {
    clear_files();
    mv_recorder_t *r = make(config(MV_REC_PER_OVER));
    record(r, 1);
    quiet(r, R);
    hear(r, R, 1000);
    quiet(r, MS(100)); /* a flicker does not split an over */
    hear(r, R, 1000);
    quiet(r, 2 * R);
    CHECK(status(r).files == 1);
    talk(r, R, 200);
    quiet(r, R);
    hear(r, 2 * R, 3000);
    record(r, 0);
    CHECK(status(r).result_files == 3 && list(".wav") == 3);
    /* made within a second of each other: numbered, never overwritten */
    int total[3] = {0};
    for (int i = 0; i < 3; i++) {
        int n = load(names[i]);
        if (count_of(1000, n)) {
            total[0]++;
            CHECK(abs(n - (MS(100) + 2 * R + MS(100) + MS(150))) <= 3 * MV_REC_BLOCK);
        } else if (count_of(200, n)) {
            total[1]++;
            CHECK(abs(n - (MS(100) + R + MS(150))) <= 3 * MV_REC_BLOCK);
        } else {
            total[2]++;
            CHECK(count_of(3000, n) == 2 * R && abs(n - (MS(100) + 2 * R)) <= MV_REC_BLOCK);
        }
    }
    CHECK(total[0] == 1 && total[1] == 1 && total[2] == 1);
    mv_recorder_destroy(r);

    /* the node's hang time separates transmissions too */
    clear_files();
    r = make(config(MV_REC_PER_OVER));
    record(r, 1);
    hear(r, R, 1000);
    hear(r, 4 * R, 0);
    hear(r, R, 3000);
    hear(r, 4 * R, 0);
    record(r, 0);
    CHECK(status(r).result_files == 2 && list(".wav") == 2);
    for (int i = 0; i < 2; i++) CHECK(load(names[i]) < R + MS(300));
    mv_recorder_destroy(r);

    /* without our own audio, transmitting alone records nothing */
    clear_files();
    mv_rec_cfg_t c = config(MV_REC_PER_OVER);
    c.outgoing = 0;
    r = make(c);
    record(r, 1);
    talk(r, R, 200);
    record(r, 0);
    CHECK(list(".wav") == 0);
    mv_recorder_destroy(r);
}

static void splitting(void) {
    clear_files();
    mv_rec_cfg_t c = config(MV_REC_CONTINUOUS);
    c.file_min = 1;
    mv_recorder_t *r = make(c);
    record(r, 1);
    hear(r, 150 * R, 7);
    record(r, 0);
    CHECK(status(r).result_files == 3 && status(r).result_seconds == 150);
    CHECK(list(".wav") == 3);
    int n[3], sum = 0;
    for (int i = 0; i < 3; i++) sum += n[i] = load(names[i]);
    CHECK(sum == 150 * R);
    int full = (n[0] == 60 * R) + (n[1] == 60 * R) + (n[2] == 60 * R);
    CHECK(full == 2);
    mv_recorder_destroy(r);

    /* destroying the recorder finishes the file */
    clear_files();
    r = make(config(MV_REC_CONTINUOUS));
    record(r, 1);
    hear(r, R, 7);
    mv_recorder_destroy(r);
    CHECK(list(".wav") == 1 && load(names[0]) == R);
}

static void capture(void) {
    clear_files();
    mv_recorder_t *r = make(config(MV_REC_CONTINUOUS));
    mv_recorder_capture(r);
    mv_recorder_run(r);
    CHECK(status(r).result == MV_REC_EV_EMPTY && list(".wav") == 0);
    hear(r, 40 * R, 1000);
    feed(r, 20 * R, 55, 0, 0); /* not connected: not kept */
    CHECK(status(r).held_seconds == 40);
    talk(r, 30 * R, 200);
    CHECK(status(r).held_seconds == 60); /* one minute is kept */
    mv_recorder_capture(r);
    mv_recorder_run(r);
    CHECK(status(r).result == MV_REC_EV_SAVED && status(r).result_seconds == 60);
    CHECK(list(".wav") == 1 && strstr(names[0], "Z_506317_N0CALL_recent.wav"));
    CHECK(load(names[0]) == 60 * R);
    CHECK(count_of(1000, 60 * R) == 30 * R && count_of(200, 60 * R) == 30 * R);
    CHECK(samples[0] == 1000 && samples[60 * R - 1] == 200); /* oldest first */
    CHECK(count_of(55, 60 * R) == 0);
    /* saving does not use it up, and recording is not disturbed */
    clear_files();
    record(r, 1);
    hear(r, R, 3000);
    mv_recorder_capture(r);
    hear(r, R, 3000);
    record(r, 0);
    CHECK(list("_recent.wav") == 1);
    CHECK(list(".wav") == 2);
    for (int i = 0; i < 2; i++)
        if (!strstr(names[i], "_recent")) CHECK(load(names[i]) == 2 * R);
    /* a new length keeps the newest audio that fits */
    clear_files();
    mv_rec_cfg_t longer = config(MV_REC_CONTINUOUS);
    longer.capture_min = 2;
    CHECK(mv_recorder_configure(r, &longer));
    hear(r, 10 * R, 4000);
    CHECK(status(r).held_seconds == 70);
    longer.capture_min = 1;
    CHECK(mv_recorder_configure(r, &longer));
    quiet(r, MV_REC_BLOCK);
    CHECK(status(r).held_seconds == 60);
    mv_recorder_capture(r);
    mv_recorder_run(r);
    CHECK(list(".wav") == 1 && load(names[0]) == 60 * R);
    CHECK(count_of(4000, 60 * R) == 10 * R);
    CHECK(samples[60 * R - MV_REC_BLOCK - 1] == 4000 && samples[60 * R - 1] == 0);
    CHECK(samples[0] != 4000);
    /* switched off */
    clear_files();
    mv_rec_cfg_t c = config(MV_REC_CONTINUOUS);
    c.capture_min = 0;
    CHECK(mv_recorder_configure(r, &c));
    hear(r, R, 1000);
    CHECK(status(r).held_seconds == 0);
    mv_recorder_capture(r);
    mv_recorder_run(r);
    CHECK(status(r).result == MV_REC_EV_EMPTY && list(".wav") == 0);
    mv_recorder_destroy(r);
}

/* Play a replay out as the audio callback would. */
static int play(mv_recorder_t *r, int16_t *out, int cap) {
    int n = 0;
    for (int k = 0; k < cap / 128 && mv_recorder_replaying(r); k++) {
        mv_recorder_run(r);
        n += mv_recorder_replay_read(r, out + n, 128);
    }
    return n;
}

static void replay(void) {
    static int16_t out[R * 125];
    int cap = (int)(sizeof(out) / sizeof(out[0]));
    mv_recorder_t *r = make(config(MV_REC_CONTINUOUS));
    CHECK(status(r).replay_seconds == 0);
    mv_recorder_replay(r);
    CHECK(play(r, out, cap) == 0 && !mv_recorder_replaying(r));

    /* the first transmission can be replayed while it is still coming */
    quiet(r, R);
    hear(r, 2 * R, 1000);
    CHECK(status(r).replay_seconds == 2);
    quiet(r, 2 * R);
    CHECK(status(r).replay_seconds == 3); /* with a little around it */

    mv_recorder_replay(r);
    CHECK(mv_recorder_replaying(r));
    int n = play(r, out, cap);
    CHECK(!mv_recorder_replaying(r));
    CHECK(abs(n - (MV_REC_REPLAY_LEAD + 2 * R + MS(200))) <= 3 * MV_REC_BLOCK);
    CHECK(out[0] == 0 && out[MV_REC_REPLAY_LEAD - 1] == 0 &&
          out[MV_REC_REPLAY_LEAD] == 1000 && out[MV_REC_REPLAY_LEAD + 2 * R - 1] == 1000);

    /* a courtesy tone or a kerchunk does not take its place */
    hear(r, MS(400), 20000);
    quiet(r, R);
    CHECK(status(r).replay_seconds == 3);
    /* nor does a long carrier with nothing on it */
    hear(r, 5 * R, 20);
    quiet(r, R);
    mv_recorder_replay(r);
    n = play(r, out, cap);
    CHECK(out[MV_REC_REPLAY_LEAD] == 1000);

    /* while the node stays keyed, silence ends one transmission */
    hear(r, 2 * R, 5000);
    hear(r, 3 * R, 0);
    hear(r, 2 * R, -4000);
    hear(r, 3 * R, 0);
    CHECK(status(r).replay_seconds == 3);
    mv_recorder_replay(r);
    n = play(r, out, cap);
    CHECK(out[MV_REC_REPLAY_LEAD + MS(200) + 200] == -4000);
    quiet(r, R);

    /* silence around the sound is left out */
    hear(r, 3 * R, 0);
    hear(r, 2 * R, -3000);
    hear(r, 3 * R, 0);
    quiet(r, R);
    mv_recorder_replay(r);
    n = play(r, out, cap);
    CHECK(abs(n - (MV_REC_REPLAY_LEAD + 2 * R + MS(400))) <= 3 * MV_REC_BLOCK);
    CHECK(out[MV_REC_REPLAY_LEAD + MS(200) + 200] == -3000);

    /* our own transmissions are not replayed */
    talk(r, 3 * R, 200);
    quiet(r, R);
    mv_recorder_replay(r);
    play(r, out, cap);
    CHECK(out[MV_REC_REPLAY_LEAD + MS(200) + 200] == -3000);

    /* stopping, and starting again at once, leaves nothing behind */
    mv_recorder_replay(r);
    mv_recorder_run(r);
    CHECK(mv_recorder_replay_read(r, out, 128) == 128);
    mv_recorder_replay(r); /* the second press stops */
    CHECK(!mv_recorder_replaying(r));
    CHECK(mv_recorder_replay_read(r, out, 128) == 0);
    mv_recorder_run(r);
    mv_recorder_replay(r);
    mv_recorder_run(r);
    mv_recorder_replay_stop(r);
    mv_recorder_replay(r); /* before the recorder has noticed */
    n = play(r, out, cap);
    CHECK(abs(n - (MV_REC_REPLAY_LEAD + 2 * R + MS(400))) <= 3 * MV_REC_BLOCK);
    CHECK(out[MV_REC_REPLAY_LEAD - 1] == 0);

    /* a very long transmission keeps its end */
    hear(r, 100 * R, 1111);
    hear(r, 60 * R, 2222);
    quiet(r, R);
    CHECK(status(r).replay_seconds >= 119 && status(r).replay_seconds <= 120);
    mv_recorder_replay(r);
    n = play(r, out, cap);
    CHECK(n > MV_REC_REPLAY_LEAD + 119 * R && n <= MV_REC_REPLAY_LEAD + 120 * R);
    CHECK(out[MV_REC_REPLAY_LEAD] == 1111 && out[n - MS(300)] == 2222);
    mv_recorder_destroy(r);
}

static void trouble(void) {
    clear_files();
    /* too little room */
    mv_rec_options_t opt = {.free_floor = UINT64_MAX / 2, .manual = 1};
    mv_recorder_t *r = mv_recorder_create(out_dir, root, &opt, keep_log);
    CHECK(r);
    mv_recorder_record(r, 1);
    mv_recorder_run(r);
    CHECK(!status(r).recording && status(r).result == MV_REC_EV_FULL);
    hear(r, R, 5);
    mv_recorder_capture(r);
    mv_recorder_run(r);
    CHECK(status(r).result == MV_REC_EV_FULL && list(".wav") == 0);
    mv_recorder_destroy(r);

    /* nowhere to write */
    char nowhere[600];
    snprintf(nowhere, sizeof(nowhere), "%s/no/such/place", root);
    opt.free_floor = 1;
    r = mv_recorder_create(nowhere, root, &opt, keep_log);
    CHECK(r);
    mv_recorder_record(r, 1);
    mv_recorder_run(r);
    CHECK(!status(r).recording && status(r).result == MV_REC_EV_FAILED);
    hear(r, R, 5);
    mv_recorder_capture(r);
    mv_recorder_run(r);
    CHECK(status(r).result == MV_REC_EV_FAILED);
    mv_recorder_destroy(r);

    /* more audio than it can take is counted, not waited for */
    r = mv_recorder_create(out_dir, root, &opt, keep_log);
    mv_rec_block_t b;
    memset(&b, 0, sizeof(b));
    b.n = MV_REC_BLOCK;
    for (int i = 0; i < 5000; i++) mv_recorder_block(r, &b);
    mv_recorder_run(r);
    CHECK(status(r).dropped == 5000 - 2048);
    mv_recorder_destroy(r);
}

/* A steady tone from the node, in step from one call to the next. */
static void hear_tone(mv_recorder_t *r, int count, double hz, int amp) {
    static long at;
    for (int done = 0, k = 0; done < count; k++) {
        mv_rec_block_t b;
        memset(&b, 0, sizeof(b));
        b.n = (uint16_t)(count - done < MV_REC_BLOCK ? count - done : MV_REC_BLOCK);
        for (int i = 0; i < b.n; i++)
            b.rx[i] = (int16_t)lrint(amp * sin(2 * M_PI * hz * (double)(at++) / R));
        b.flags = MV_REC_CONNECTED | MV_REC_RX;
        b.node = node;
        b.rate = codec_rate;
        mv_recorder_block(r, &b);
        done += b.n;
        if (k % 1000 == 999) mv_recorder_run(r);
    }
    mv_recorder_run(r);
}

/* The level of a tone in a stretch of the loaded file. */
static double level_of(double hz, int from, int count) {
    double re = 0, im = 0;
    for (int i = 0; i < count; i++) {
        re += samples[from + i] * cos(2 * M_PI * hz * i / rate_read);
        im += samples[from + i] * sin(2 * M_PI * hz * i / rate_read);
    }
    return 2 * hypot(re, im) / count;
}

/* Files at the codec's rate. */
static void rates(void) {
    static const uint32_t codec[] = {8000, 16000, 48000};
    mv_rec_cfg_t c = config(MV_REC_CONTINUOUS);
    c.full_rate = 0;
    for (int k = 0; k < 3; k++) {
        clear_files();
        codec_rate = codec[k];
        mv_recorder_t *r = make(c);
        record(r, 1);
        hear_tone(r, 4 * R, 1000, 10000);
        record(r, 0);
        CHECK(status(r).result_seconds == 4);
        CHECK(list(".wav") == 1);
        int n = load(names[0]);
        CHECK(rate_read == codec[k]);
        CHECK(abs(n - (int)(4 * codec[k])) <= 4);
        CHECK(fabs(level_of(1000, (int)codec[k], (int)codec[k]) - 10000) < 60);
        /* in step with what went in, to within a sample */
        double in = 0, out = 0;
        for (int i = (int)codec[k]; i < 2 * (int)codec[k]; i++) {
            out += samples[i] * sin(2 * M_PI * 1000 * i / (double)codec[k]);
            in += samples[i] * cos(2 * M_PI * 1000 * i / (double)codec[k]);
        }
        double late = atan2(in, out) / (2 * M_PI * 1000); /* seconds */
        CHECK(fabs(late) < 1.0 / codec[k]);
        mv_recorder_destroy(r);
    }

    /* what an 8 kHz file cannot hold is removed, not folded down */
    clear_files();
    codec_rate = 8000;
    mv_recorder_t *r = make(c);
    record(r, 1);
    hear_tone(r, 2 * R, 6000, 10000);
    record(r, 0);
    CHECK(list(".wav") == 1 && load(names[0]) > 8000);
    for (int i = 4000; i < 12000; i++) CHECK(abs(samples[i]) < 8);
    mv_recorder_destroy(r);

    /* only a connection is recorded: nothing before it, and its end ends the
     * file while the recording carries on */
    clear_files();
    r = make(c);
    record(r, 1);
    feed(r, 3 * R, 0, 0, 0);
    CHECK(list(".wav") == 0 && status(r).seconds == 0);
    hear(r, R, 1000);
    feed(r, R, 0, 0, 0);
    CHECK(status(r).recording == 1 && status(r).seconds == 1);
    CHECK(list(".wav") == 1 && strstr(names[0], "_506317_N0CALL.wav"));
    CHECK(abs(load(names[0]) - 8000) <= 4 && rate_read == 8000); /* complete */
    feed(r, 5 * R, 0, 0, 0);
    CHECK(status(r).seconds == 1);
    record(r, 0);
    CHECK(status(r).result_files == 1 && status(r).result_seconds == 1);
    CHECK(list(".wav") == 1 && abs(load(names[0]) - 8000) <= 4);
    /* never connected: nothing */
    clear_files();
    record(r, 1);
    feed(r, R, 0, 0, 0);
    record(r, 0);
    CHECK(list(".wav") == 0 && status(r).result == MV_REC_EV_STOPPED &&
          status(r).result_files == 0);

    /* each connection has a file of its own, also to the same node again */
    record(r, 1);
    hear(r, R, 1000);
    feed(r, R, 0, 0, 0);
    hear(r, R, 1000);
    feed(r, R, 0, 0, 0);
    codec_rate = 16000;
    node = 2999;
    hear(r, 3 * R, 1000);
    record(r, 0);
    CHECK(status(r).result_files == 3 && status(r).result_seconds == 5);
    CHECK(list(".wav") == 3);
    int narrow = 0, wide = 0;
    for (int i = 0; i < 3; i++) {
        int n = load(names[i]);
        if (rate_read == 8000) {
            narrow++;
            CHECK(abs(n - 8000) <= 4 && strstr(names[i], "_506317_N0CALL"));
        } else {
            wide++;
            CHECK(rate_read == 16000 && abs(n - 48000) <= 4 && strstr(names[i], "_2999"));
        }
    }
    CHECK(narrow == 2 && wide == 1);
    node = 506317;
    mv_recorder_destroy(r);

    /* the same at 44.1 kHz */
    clear_files();
    codec_rate = 8000;
    c.full_rate = 1;
    r = make(c);
    record(r, 1);
    feed(r, R, 0, 0, 0);
    CHECK(list(".wav") == 0);
    hear(r, R, 1000);
    feed(r, R, 0, 0, 0);
    hear(r, R, 1000);
    record(r, 0);
    CHECK(list(".wav") == 2 && status(r).result_seconds == 2);
    for (int i = 0; i < 2; i++) CHECK(load(names[i]) == R && rate_read == R);
    mv_recorder_destroy(r);
    c.full_rate = 0;

    /* connected before Record was pressed */
    clear_files();
    r = make(c);
    quiet(r, R);
    record(r, 1);
    hear(r, R, 1000);
    record(r, 0);
    CHECK(list(".wav") == 1 && abs(load(names[0]) - 8000) <= 4);
    mv_recorder_destroy(r);

    /* transmissions only: the end of one is kept when the connection ends */
    clear_files();
    c.mode = MV_REC_COMPRESSED;
    r = make(c);
    record(r, 1);
    hear(r, R, 1000);
    quiet(r, MS(100));
    feed(r, 2 * R, 0, 0, 0);
    CHECK(list(".wav") == 1 && abs(load(names[0]) - 8800) <= 100);
    hear(r, R, 1000);
    record(r, 0);
    CHECK(list(".wav") == 2);
    mv_recorder_destroy(r);
    c.mode = MV_REC_CONTINUOUS;

    /* splitting by length, at the file's own rate */
    clear_files();
    codec_rate = 8000;
    c.file_min = 1;
    r = make(c);
    record(r, 1);
    hear_tone(r, 90 * R, 500, 8000);
    record(r, 0);
    CHECK(list(".wav") == 2);
    int a = load(names[0]), b = load(names[1]);
    CHECK((a == 480000) != (b == 480000));
    CHECK(abs(a + b - 720000) <= 4);
    mv_recorder_destroy(r);
    c.file_min = 15;

    /* transmissions and their time log */
    clear_files();
    codec_rate = 16000;
    c.mode = MV_REC_COMPRESSED;
    c.time_log = 1;
    r = make(c);
    record(r, 1);
    quiet(r, R);
    hear(r, R, 1000);
    quiet(r, 5 * R);
    hear(r, R, 1000);
    record(r, 0);
    CHECK(list(".wav") == 1);
    CHECK(abs(load(names[0]) - 16000 * 26 / 10) <= 200 && rate_read == 16000);
    CHECK(list(".txt") == 1);
    char p[600], text[600] = "";
    snprintf(p, sizeof(p), "%s/%s", out_dir, names[0]);
    FILE *f = fopen(p, "r");
    CHECK(f && fread(text, 1, sizeof(text) - 1, f) > 0);
    fclose(f);
    CHECK(strstr(text, "\n0:00:00.1\t") && strstr(text, "\n0:00:01.6\t"));
    mv_recorder_destroy(r);

    clear_files();
    c.mode = MV_REC_PER_OVER;
    c.time_log = 0;
    r = make(c);
    record(r, 1);
    quiet(r, R);
    hear(r, R, 1000);
    quiet(r, 2 * R);
    hear(r, R, 3000);
    quiet(r, 2 * R);
    record(r, 0);
    CHECK(list(".wav") == 2);
    for (int i = 0; i < 2; i++) CHECK(abs(load(names[i]) - 16000 * 125 / 100) <= 100);
    mv_recorder_destroy(r);

    /* saved recent audio takes the latest connection's rate, whole */
    clear_files();
    c = config(MV_REC_CONTINUOUS);
    c.full_rate = 0;
    r = make(c);
    codec_rate = 16000;
    hear_tone(r, 50 * R, 1000, 10000);
    codec_rate = 8000;
    hear_tone(r, 20 * R, 700, 10000);
    feed(r, R, 0, 0, 0); /* saved after disconnecting */
    mv_recorder_capture(r);
    mv_recorder_run(r);
    CHECK(status(r).result == MV_REC_EV_SAVED && status(r).result_seconds == 60);
    CHECK(list("_recent.wav") == 1);
    int n = load(names[0]);
    CHECK(rate_read == 8000 && abs(n - 480000) <= 4);
    CHECK(fabs(level_of(1000, 8000, 8000) - 10000) < 60);
    CHECK(fabs(level_of(700, n - 8000, 7900) - 10000) < 150);
    /* or the Move's, if asked */
    clear_files();
    c.full_rate = 1;
    CHECK(mv_recorder_configure(r, &c));
    mv_recorder_capture(r);
    mv_recorder_run(r);
    CHECK(list(".wav") == 1 && load(names[0]) == 60 * R && rate_read == R);
    mv_recorder_destroy(r);
}

/* With its own thread. */
static void threaded(void) {
    clear_files();
    mv_rec_options_t opt = {.free_floor = 1};
    mv_recorder_t *r = mv_recorder_create(out_dir, root, &opt, keep_log);
    CHECK(r);
    mv_recorder_record(r, 1);
    mv_rec_block_t b;
    memset(&b, 0, sizeof(b));
    b.n = MV_REC_BLOCK;
    b.flags = MV_REC_CONNECTED | MV_REC_RX;
    b.rate = 16000;
    for (int i = 0; i < 700; i++) {
        for (int k = 0; k < b.n; k++) b.rx[k] = 5000;
        mv_recorder_block(r, &b);
        if (i % 10 == 0) usleep(3000);
    }
    usleep(100000);
    CHECK(status(r).recording && status(r).replay_seconds >= 2);
    mv_recorder_replay(r);
    int16_t out[128];
    int got = 0;
    for (int i = 0; i < 20000 && mv_recorder_replaying(r); i++) {
        int n = mv_recorder_replay_read(r, out, 128);
        got += n;
        if (!n) usleep(1000);
    }
    CHECK(!mv_recorder_replaying(r) && got > MV_REC_REPLAY_LEAD + 700 * 128 - R / 2);
    mv_recorder_destroy(r);
    CHECK(list(".wav") == 1);
    int n = load(names[0]);
    CHECK(rate_read == 16000 && abs(n - (int)(700 * 128 * 16000LL / R)) <= 3);
}

int main(void) {
    snprintf(root, sizeof(root), "/tmp/mvrec.XXXXXX");
    CHECK(mkdtemp(root));
    snprintf(out_dir, sizeof(out_dir), "%s/Movestar", root);
    char path[600];
    snprintf(path, sizeof(path), "%s/state", root);
    CHECK(mkdir(path, 0700) == 0);
    snprintf(path, sizeof(path), "%s/state/nodedb.txt", root);
    FILE *f = fopen(path, "w");
    CHECK(f);
    fputs("5063170|W9ZZ|other|x\n506317|n0call|A node|Somewhere\n", f);
    fclose(f);

    continuous();
    compressed();
    per_over();
    splitting();
    capture();
    replay();
    trouble();
    rates();
    threaded();

    CHECK(strstr(logs, "recording started"));
    clear_files();
    rmdir(out_dir);
    unlink(path);
    snprintf(path, sizeof(path), "%s/state", root);
    rmdir(path);
    rmdir(root);
    puts("ok");
    return 0;
}
