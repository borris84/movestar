#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "recorder.h"
#include "resample.h"
#include "ring.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define LOOP_MS 10
#define BLOCKS 2048     /* about 6 s, for when the disk stalls */
#define REPLAY_RING 8192 /* about 190 ms */
#define CONFIGS 4
#define FREE_FLOOR (500ull * 1024 * 1024)
#define HEADER_BYTES 44
#define STEM_MAX 640
#define CONVERT_IN 512
#define CONVERT_OUT 600 /* the most CONVERT_IN samples become, at 48 kHz */

/* The rates files can have besides the Move's own, and their filter edges. */
static const struct {
    uint32_t rate;
    double pass, stop;
} RATES[] = {{8000, 3600, 4000}, {16000, 7200, 8000}, {48000, 20000, 22050}};
#define RATE_COUNT 3

/* Audio on its way from 44.1 kHz to a file's rate. */
typedef struct {
    mv_resampler_t *rs; /* NULL: as it is */
    uint32_t skip;      /* outputs of filter delay still to drop */
} convert_t;

#define SAMPLES_MS(ms) ((uint32_t)((uint64_t)(ms) * MV_REC_RATE / 1000))
/* A node stays keyed, sending silence, for some seconds after a station stops
 * talking. So a transmission has ended when nobody has been keyed for HANG, or
 * when a keyed node has been silent for HOLD. */
#define HANG SAMPLES_MS(300)
#define HOLD SAMPLES_MS(1500)
#define REPLAY_HANG SAMPLES_MS(500)
#define REPLAY_HOLD SAMPLES_MS(2000)
/* Kept after a transmission (audio still on its way to the speaker when the key
 * drops) and before the next. */
#define TAIL SAMPLES_MS(150)
#define PRE SAMPLES_MS(100)
#define HELD_MAX (HOLD + MV_REC_BLOCK)
#define CHECK_EVERY SAMPLES_MS(5000) /* free space and the file header */
/* A transmission worth replaying has this much sound in it, which courtesy
 * tones and the like do not. */
#define REPLAY_MIN_LOUD SAMPLES_MS(1000)
#define LOUD 104 /* peaks above -50 dBFS are sound */
#define REPLAY_MARGIN SAMPLES_MS(200)
#define REPLAY_MAX ((uint32_t)MV_REC_REPLAY_MAX_SECONDS * MV_REC_RATE)

/* One transmission received: a ring that keeps its last REPLAY_MAX samples. */
typedef struct {
    int16_t *s;
    uint64_t length;               /* samples since it began */
    uint64_t loud_first, loud_end; /* where its sound starts and ends */
    uint32_t loud;                 /* how much sound */
    uint32_t silent;               /* since the last of it */
} over_t;

typedef struct {
    FILE *f;
    FILE *log;
    char path[STEM_MAX + 8];
    char stem[STEM_MAX]; /* the path without ".wav" */
    uint32_t rate;
    uint32_t samples; /* at that rate */
    uint32_t node;    /* in the name */
} wav_t;

struct mv_recorder {
    char dir[512], module_dir[512];
    uint64_t floor;
    void (*log)(const char *msg);
    pthread_t thread;
    int thread_started, manual, made;
    atomic_bool running;

    /* audio -> recorder */
    mv_ring_t blocks, configs;
    mv_rec_block_t *block_store;
    mv_rec_cfg_t config_store[CONFIGS];
    atomic_uint record_cmd; /* sequence << 1 | on */
    unsigned record_seq;    /* audio */
    atomic_uint capture_cmd;
    atomic_uint dropped;

    /* replay: items are generation << 16 | sample */
    mv_ring_t replay;
    uint32_t replay_store[REPLAY_RING];
    atomic_uint replay_want; /* generation to play, 0: none */
    atomic_uint replay_done; /* generation written completely */
    unsigned replay_gen;     /* audio */

    /* recorder -> audio */
    mv_rec_status_t status_buf[2];
    atomic_uint status_active;

    /* recorder thread */
    mv_rec_cfg_t cfg;
    unsigned record_seen, capture_seen;
    mv_rec_status_t status;
    wav_t wav;
    uint64_t written;   /* of this recording, in samples at 44.1 kHz */
    uint32_t unchecked; /* of those, since the header and free space were seen to */
    mv_resampler_t *resamplers[RATE_COUNT];
    convert_t convert; /* of the file being recorded */
    uint32_t live_rate; /* codec rate of this recording's connection, 0: none yet */
    /* segmentation of the live recording. held: the quiet since the last sound,
     * not yet written or, between transmissions, the last of it */
    int16_t *held;
    uint32_t held_n, quiet, rx_left, tx_left;
    int in_segment, wrote_any;

    int16_t *cap;
    uint32_t cap_size, cap_at, cap_fill, cap_node, cap_rate;

    over_t current, last;
    int in_over;
    uint32_t over_left;

    int16_t *play;
    uint32_t play_length, play_at; /* at counts the lead-in too */
    unsigned play_gen;
};

void mv_rec_defaults(mv_rec_cfg_t *c) {
    c->mode = MV_REC_CONTINUOUS;
    c->pause_ms = 500;
    c->outgoing = 1;
    c->capture_min = 5;
    c->file_min = 15;
    c->time_log = 0;
    c->full_rate = 0;
}

static void note(mv_recorder_t *r, const char *what, const char *detail) {
    char line[200];
    snprintf(line, sizeof(line), "%.80s%s%.100s", what, *detail ? ": " : "", detail);
    if (r->log) r->log(line);
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void event(mv_recorder_t *r, mv_rec_event_t result, int seconds, int files) {
    r->status.event++;
    r->status.result = result;
    r->status.result_seconds = seconds;
    r->status.result_files = files;
}

/* ---------------------------------------------------------------- files */

static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

/* 16-bit mono PCM. */
static void header(uint8_t *h, uint32_t samples, uint32_t rate) {
    memcpy(h, "RIFF....WAVEfmt ", 16);
    put32(h + 4, 36 + samples * 2);
    put32(h + 16, 16);
    put32(h + 20, 1u | 1u << 16); /* PCM, one channel */
    put32(h + 24, rate);
    put32(h + 28, rate * 2);
    put32(h + 32, 2u | 16u << 16); /* bytes per frame, bits per sample */
    memcpy(h + 36, "data", 4);
    put32(h + 40, samples * 2);
}

static int room_for(const mv_recorder_t *r, uint64_t bytes) {
    struct statvfs v;
    if (statvfs(r->dir, &v) != 0) return 1; /* writing will tell */
    return (uint64_t)v.f_bavail * v.f_frsize >= r->floor + bytes;
}

static int have_dir(const mv_recorder_t *r) {
    struct stat st;
    if (mkdir(r->dir, 0755) != 0 && errno != EEXIST) return 0;
    return stat(r->dir, &st) == 0 && S_ISDIR(st.st_mode);
}

/* The node's call sign from the directory ("node|call|..."), or "". Only
 * letters, digits and "-" are kept, since it goes into a file name. */
static void call_of(const mv_recorder_t *r, uint32_t node, char *out, size_t cap) {
    out[0] = '\0';
    char path[600], want[16], line[512];
    snprintf(path, sizeof(path), "%s/state/nodedb.txt", r->module_dir);
    int n = snprintf(want, sizeof(want), "%u|", node);
    FILE *f = fopen(path, "re");
    if (!f) return;
    int at_start = 1;
    while (fgets(line, sizeof(line), f)) {
        if (at_start && strncmp(line, want, (size_t)n) == 0) {
            size_t k = 0;
            for (const char *p = line + n; *p && *p != '|' && *p != '\n' && k + 1 < cap; p++)
                if (isalnum((unsigned char)*p) || *p == '-')
                    out[k++] = (char)toupper((unsigned char)*p);
            out[k] = '\0';
            break;
        }
        at_start = strchr(line, '\n') != NULL;
    }
    fclose(f);
}

static void node_part(const mv_recorder_t *r, uint32_t node, char *out, size_t cap) {
    out[0] = '\0';
    if (!node) return;
    char call[16];
    call_of(r, node, call, sizeof(call));
    snprintf(out, cap, "_%u%s%s", node, *call ? "_" : "", call);
}

/* <dir>/20261129-143502Z_506317_W1AW<suffix>.wav, not overwriting anything.
 * The time is UTC, which the Z says. */
static FILE *create_file(mv_recorder_t *r, uint32_t node, const char *suffix, char *stem,
                         size_t stem_cap, char *path, size_t path_cap) {
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char when[24], who[40];
    strftime(when, sizeof(when), "%Y%m%d-%H%M%SZ", &tm);
    node_part(r, node, who, sizeof(who));
    for (int k = 1; k < 1000; k++) {
        char again[8] = "";
        if (k > 1) snprintf(again, sizeof(again), "-%d", k);
        snprintf(stem, stem_cap, "%s/%s%s%s%s", r->dir, when, who, suffix, again);
        snprintf(path, path_cap, "%s.wav", stem);
        FILE *f = fopen(path, "wbxe");
        if (f) return f;
        if (errno != EEXIST) break;
    }
    return NULL;
}

/* Make the header match what has been written, so the file stays readable even
 * if the power goes. */
static int patch_header(FILE *f, uint32_t samples, uint32_t rate) {
    uint8_t h[HEADER_BYTES];
    header(h, samples, rate);
    if (fflush(f) != 0) return 0;
    return pwrite(fileno(f), h, sizeof(h), 0) == (ssize_t)sizeof(h);
}

/* ---------------------------------------------------------------- sample rate */

/* The rate a file should have, given the codec's; 0 while that is not known. */
static uint32_t file_rate(const mv_recorder_t *r, uint32_t codec_rate) {
    if (r->cfg.full_rate) return MV_REC_RATE;
    if (!codec_rate) return 0;
    for (int i = 0; i < RATE_COUNT; i++)
        if (RATES[i].rate == codec_rate) return codec_rate;
    return MV_REC_RATE;
}

static int rate_index(uint32_t rate) {
    for (int i = 0; i < RATE_COUNT; i++)
        if (RATES[i].rate == rate) return i;
    return -1;
}

static void convert_start(convert_t *c, mv_resampler_t *rs, uint32_t rate) {
    c->rs = rs;
    c->skip = 0;
    if (!rs) return;
    mv_resampler_reset(rs);
    /* the filter delays by half its length; leaving that out keeps the file in
     * step with what was recorded */
    c->skip = (uint32_t)(((uint64_t)mv_resampler_tail(rs) * rate + MV_REC_RATE) /
                         (2 * MV_REC_RATE));
}

/* At most CONVERT_IN samples (x == NULL: silence) into out; returns how many. */
static uint32_t convert_run(convert_t *c, const int16_t *x, uint32_t n, int16_t *out) {
    if (!c->rs) {
        if (x) memcpy(out, x, (size_t)n * sizeof(int16_t));
        else memset(out, 0, (size_t)n * sizeof(int16_t));
        return n;
    }
    float in[CONVERT_IN], at[CONVERT_OUT];
    for (uint32_t i = 0; i < n; i++) in[i] = x ? x[i] : 0.0f;
    uint32_t got = (uint32_t)mv_resampler_process(c->rs, in, n, at);
    uint32_t from = c->skip < got ? c->skip : got;
    c->skip -= from;
    for (uint32_t i = from; i < got; i++) {
        float v = at[i] > 32767.0f ? 32767.0f : at[i] < -32768.0f ? -32768.0f : at[i];
        out[i - from] = (int16_t)lrintf(v);
    }
    return got - from;
}

/* Silence to feed in at the end, so that the last of the audio comes out. */
static uint32_t convert_delay(const convert_t *c) {
    return c->rs ? (uint32_t)(mv_resampler_tail(c->rs) / 2 + 1) : 0;
}

/* ---------------------------------------------------------------- the file */

static void close_wav(mv_recorder_t *r) {
    wav_t *w = &r->wav;
    if (!w->f) return;
    int ok = patch_header(w->f, w->samples, w->rate);
    ok = fclose(w->f) == 0 && ok;
    w->f = NULL;
    if (w->log) fclose(w->log);
    if (!ok) note(r, "recording not finished cleanly", base_name(w->path));
    else note(r, "recorded", base_name(w->path));
    w->log = NULL;
}

static int open_wav(mv_recorder_t *r, uint32_t node, uint32_t rate) {
    wav_t *w = &r->wav;
    w->f = create_file(r, node, "", w->stem, sizeof(w->stem), w->path, sizeof(w->path));
    if (!w->f) return 0;
    setvbuf(w->f, NULL, _IOFBF, 65536);
    w->samples = 0;
    w->rate = rate;
    w->node = node;
    uint8_t h[HEADER_BYTES];
    header(h, 0, rate);
    if (fwrite(h, 1, sizeof(h), w->f) != sizeof(h)) return 0;
    if (r->cfg.time_log) {
        char log_path[STEM_MAX + 8];
        snprintf(log_path, sizeof(log_path), "%s.txt", w->stem);
        w->log = fopen(log_path, "wxe");
        if (w->log) fputs("position\ttime (UTC)\twho\n", w->log);
    }
    r->status.files++;
    return 1;
}

static uint32_t longest_file(const mv_recorder_t *r) {
    return (uint32_t)r->cfg.file_min * 60u * r->wav.rate;
}

/* Close the file at the end of the audio in it (not at a split, where the audio
 * carries on into the next). */
static void finish_wav(mv_recorder_t *r) {
    wav_t *w = &r->wav;
    if (!w->f) return;
    int16_t out[CONVERT_OUT];
    for (uint32_t left = convert_delay(&r->convert); left;) {
        uint32_t c = left < CONVERT_IN ? left : CONVERT_IN;
        uint32_t m = convert_run(&r->convert, NULL, c, out);
        uint32_t room = longest_file(r) > w->samples ? longest_file(r) - w->samples : 0;
        if (m > room) m = room;
        if (fwrite(out, sizeof(int16_t), m, w->f) != m) break;
        w->samples += m;
        left -= c;
    }
    close_wav(r);
}

/* ---------------------------------------------------------------- live recording */

static int seconds_written(const mv_recorder_t *r) {
    return (int)(r->written / MV_REC_RATE);
}

static void write_audio(mv_recorder_t *r, const int16_t *x, uint32_t n, uint32_t node);

static void new_segments(mv_recorder_t *r) {
    r->held_n = r->quiet = 0;
    r->in_segment = r->wrote_any = 0;
}

/* Finish the file, if there is one: its connection ended, or the recording is
 * being stopped. */
static void end_file(mv_recorder_t *r) {
    /* the end of a transmission that was still being listened to */
    if (r->cfg.mode != MV_REC_CONTINUOUS && r->in_segment) {
        r->in_segment = 0;
        write_audio(r, r->held, r->held_n < TAIL ? r->held_n : TAIL, r->wav.node);
    }
    finish_wav(r);
    new_segments(r);
    r->rx_left = r->tx_left = 0;
}

static void stop_recording(mv_recorder_t *r, mv_rec_event_t why) {
    if (!r->status.recording) return;
    if (why == MV_REC_EV_STOPPED) {
        end_file(r);
        if (!r->status.recording) return; /* that failed, and has been reported */
    } else {
        close_wav(r);
    }
    r->status.recording = 0;
    r->status.seconds = seconds_written(r);
    event(r, why, r->status.seconds, r->status.files);
    note(r, why == MV_REC_EV_FULL ? "recording stopped, storage nearly full"
            : why == MV_REC_EV_FAILED ? "recording failed"
                                      : "recording stopped", "");
}

static void start_recording(mv_recorder_t *r) {
    if (r->status.recording) return;
    r->status.files = 0;
    r->status.seconds = 0;
    if (!have_dir(r)) {
        note(r, "cannot make the recordings folder", "");
        event(r, MV_REC_EV_FAILED, 0, 0);
        return;
    }
    if (!room_for(r, 0)) {
        event(r, MV_REC_EV_FULL, 0, 0);
        note(r, "not recording, storage nearly full", "");
        return;
    }
    r->status.recording = 1;
    r->written = 0;
    r->unchecked = r->live_rate = 0;
    r->rx_left = r->tx_left = 0;
    new_segments(r);
    event(r, MV_REC_EV_STARTED, 0, 0);
    note(r, "recording started", "");
}

/* Converted audio into the file, going on to a new one when it is full. */
static int put_samples(mv_recorder_t *r, const int16_t *x, uint32_t n, uint32_t node) {
    wav_t *w = &r->wav;
    while (n) {
        if (w->samples >= longest_file(r)) {
            uint32_t rate = w->rate;
            close_wav(r);
            if (!open_wav(r, node, rate)) return 0;
        }
        uint32_t room = longest_file(r) - w->samples, c = n < room ? n : room;
        if (fwrite(x, sizeof(int16_t), c, w->f) != c) return 0;
        w->samples += c;
        x += c;
        n -= c;
    }
    return 1;
}

/* Append to the recording, opening files as needed. x == NULL writes silence. */
static void write_audio(mv_recorder_t *r, const int16_t *x, uint32_t n, uint32_t node) {
    uint32_t rate = file_rate(r, r->live_rate);
    if (!rate) return; /* nothing to record until a connection sets the rate */
    while (n && r->status.recording) {
        wav_t *w = &r->wav;
        if (w->f && w->rate != rate) finish_wav(r);
        if (!w->f) {
            int i = rate_index(rate);
            convert_start(&r->convert, i < 0 ? NULL : r->resamplers[i], rate);
            if (!open_wav(r, node, rate)) {
                stop_recording(r, MV_REC_EV_FAILED);
                return;
            }
        }
        uint32_t c = n < CONVERT_IN ? n : CONVERT_IN;
        int16_t out[CONVERT_OUT];
        uint32_t m = convert_run(&r->convert, x, c, out);
        if (!put_samples(r, out, m, node)) {
            stop_recording(r, MV_REC_EV_FAILED);
            return;
        }
        r->written += c;
        r->unchecked += c;
        if (x) x += c;
        n -= c;
        if (r->unchecked >= CHECK_EVERY) {
            r->unchecked = 0;
            if (!patch_header(w->f, w->samples, w->rate)) stop_recording(r, MV_REC_EV_FAILED);
            else if (!room_for(r, 0)) stop_recording(r, MV_REC_EV_FULL);
        }
    }
}

static uint32_t less(uint32_t value, uint32_t by) { return value > by ? value - by : 0; }

/* A line in the time log when one side starts talking; back: how far into
 * what has been written that was. */
static void log_talker(mv_recorder_t *r, uint32_t back, uint32_t node, const char *who) {
    wav_t *w = &r->wav;
    if (!w->f || !w->log) return;
    /* a resampler still holds the last of what it was given */
    uint32_t held = r->convert.rs ? (uint32_t)((uint64_t)mv_resampler_tail(r->convert.rs) *
                                               w->rate / (2 * MV_REC_RATE)) : 0;
    uint32_t behind = (uint32_t)((uint64_t)back * w->rate / MV_REC_RATE);
    uint32_t t = less(w->samples + held, behind) / (w->rate / 10); /* tenths */
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    char when[16];
    strftime(when, sizeof(when), "%H:%M:%S", &tm);
    fprintf(w->log, "%u:%02u:%02u.%u\t%s\t%s", t / 36000, t / 600 % 60, t / 10 % 60, t % 10,
            when, who);
    if (node) fprintf(w->log, " %u", node);
    fputc('\n', w->log);
    fflush(w->log);
}

static int has_sound(const int16_t *x, uint32_t n) {
    for (uint32_t i = 0; i < n; i++)
        if (x[i] > LOUD || x[i] < -LOUD) return 1;
    return 0;
}

static void drop_held(mv_recorder_t *r, uint32_t n) {
    r->held_n -= n;
    memmove(r->held, r->held + n, (size_t)r->held_n * sizeof(int16_t));
}

/* Compressed time and one file per transmission. active: this block is part of a
 * transmission; keyed: somebody holds a key, whether or not there is sound. */
static void segment(mv_recorder_t *r, const mv_rec_block_t *b, const int16_t *mix, int active,
                    int keyed) {
    uint32_t n = b->n;
    if (active) {
        uint32_t from = 0;
        if (!r->in_segment) {
            uint32_t pre = r->held_n < PRE ? r->held_n : PRE;
            if (r->cfg.mode == MV_REC_COMPRESSED && r->wrote_any) {
                /* the silence between: what there was, up to the pause asked
                 * for; the tail of it is already written */
                uint32_t pause = SAMPLES_MS(r->cfg.pause_ms);
                if (pause < TAIL + PRE) pause = TAIL + PRE;
                uint32_t rest = less(r->quiet < pause ? r->quiet : pause, TAIL);
                if (pre > rest) pre = rest;
                write_audio(r, NULL, rest - pre, b->node);
            }
            from = r->held_n - pre;
            r->in_segment = 1;
        }
        /* inside a transmission, a pause is kept as it was */
        write_audio(r, r->held + from, r->held_n - from, b->node);
        r->held_n = r->quiet = 0;
        write_audio(r, mix, n, b->node);
        r->wrote_any = 1;
        return;
    }
    if (r->quiet < SAMPLES_MS(60000)) r->quiet += n;
    memcpy(r->held + r->held_n, mix, (size_t)n * sizeof(int16_t));
    r->held_n += n;
    if (r->in_segment && (r->held_n >= HOLD || (!keyed && r->held_n >= HANG))) {
        r->in_segment = 0;
        write_audio(r, r->held, TAIL, b->node);
        drop_held(r, TAIL);
        if (r->cfg.mode == MV_REC_PER_OVER) finish_wav(r);
    }
    if (!r->in_segment && r->held_n > PRE) drop_held(r, r->held_n - PRE);
}

/* A file holds one connection's audio. Between connections nothing is written,
 * and the recording waits for the next. */
static void live(mv_recorder_t *r, const mv_rec_block_t *b, const int16_t *mix) {
    if (!(b->flags & MV_REC_CONNECTED)) {
        end_file(r);
        return;
    }
    uint32_t n = b->n;
    int rx_keyed = (b->flags & MV_REC_RX) != 0;
    int rx = rx_keyed && has_sound(b->rx, n);
    int tx = r->cfg.outgoing && (b->flags & MV_REC_TX);
    if (b->rate) r->live_rate = b->rate;
    int rx_starts = rx && !r->rx_left, tx_starts = tx && !r->tx_left;
    r->rx_left = rx ? HOLD : less(r->rx_left, n);
    if (!rx_keyed && r->rx_left > HANG) r->rx_left = HANG;
    r->tx_left = tx ? HANG : less(r->tx_left, n);

    if (r->cfg.mode == MV_REC_CONTINUOUS) write_audio(r, mix, n, b->node);
    else segment(r, b, mix, rx || tx, rx_keyed || tx);
    if (!r->status.recording) return;
    if (rx_starts) log_talker(r, n, b->node, "received from");
    if (tx_starts) log_talker(r, n, b->node, "transmitted to");
}

/* ---------------------------------------------------------------- rolling buffer */

/* A new length keeps as much of the newest audio as fits. */
static void size_capture(mv_recorder_t *r, int minutes) {
    uint32_t size = (uint32_t)minutes * 60u * MV_REC_RATE;
    if (size == r->cap_size) return;
    int16_t *to = size ? malloc((size_t)size * sizeof(int16_t)) : NULL;
    uint32_t kept = !to ? 0 : r->cap_fill < size ? r->cap_fill : size;
    for (uint32_t i = 0; i < kept; i++)
        to[i] = r->cap[(r->cap_at + r->cap_size - kept + i) % r->cap_size];
    free(r->cap);
    r->cap = to;
    r->cap_size = to ? size : 0;
    r->cap_fill = kept;
    r->cap_at = size ? kept % size : 0;
    if (size && !to) note(r, "no memory for the recent audio buffer", "");
}

static void keep(mv_recorder_t *r, const int16_t *x, uint32_t n, uint32_t node,
                 uint32_t rate) {
    if (!r->cap_size) return;
    if (node) r->cap_node = node;
    if (rate) r->cap_rate = rate;
    for (uint32_t i = 0; i < n; i++) {
        r->cap[r->cap_at] = x[i];
        r->cap_at = r->cap_at + 1 == r->cap_size ? 0 : r->cap_at + 1;
    }
    r->cap_fill = r->cap_size - r->cap_fill > n ? r->cap_fill + n : r->cap_size;
}

/* The rolling buffer into an open file, at the given rate, oldest first. */
static int write_capture(mv_recorder_t *r, FILE *f, convert_t *c, uint32_t rate) {
    uint32_t samples = 0, delay = convert_delay(c);
    uint8_t h[HEADER_BYTES];
    header(h, 0, rate);
    if (fwrite(h, 1, sizeof(h), f) != sizeof(h)) return 0;
    uint32_t at = (r->cap_at + r->cap_size - r->cap_fill) % r->cap_size;
    for (uint32_t left = r->cap_fill; left || delay;) {
        const int16_t *x = NULL; /* after the audio, silence to bring out its end */
        uint32_t n = delay < CONVERT_IN ? delay : CONVERT_IN;
        if (left) {
            n = left < CONVERT_IN ? left : CONVERT_IN;
            if (n > r->cap_size - at) n = r->cap_size - at;
            x = r->cap + at;
            at = (at + n) % r->cap_size;
            left -= n;
        } else {
            delay -= n;
        }
        int16_t out[CONVERT_OUT];
        uint32_t m = convert_run(c, x, n, out);
        if (fwrite(out, sizeof(int16_t), m, f) != m) return 0;
        samples += m;
    }
    return patch_header(f, samples, rate);
}

static void save_capture(mv_recorder_t *r) {
    if (!r->cap_fill) {
        event(r, MV_REC_EV_EMPTY, 0, 0);
        return;
    }
    if (!have_dir(r)) {
        event(r, MV_REC_EV_FAILED, 0, 0);
        return;
    }
    uint32_t rate = file_rate(r, r->cap_rate);
    if (!rate) rate = MV_REC_RATE;
    if (!room_for(r, (uint64_t)r->cap_fill * rate / MV_REC_RATE * 2)) {
        event(r, MV_REC_EV_FULL, 0, 0);
        return;
    }
    /* its own resampler, so that a recording going on is not disturbed */
    int i = rate_index(rate);
    mv_resampler_t *rs = i < 0 ? NULL
        : mv_resampler_create(MV_REC_RATE, (int)rate, RATES[i].pass, RATES[i].stop);
    char stem[STEM_MAX], path[STEM_MAX + 8];
    FILE *f = i >= 0 && !rs ? NULL
        : create_file(r, r->cap_node, "_recent", stem, sizeof(stem), path, sizeof(path));
    if (!f) {
        mv_resampler_destroy(rs);
        event(r, MV_REC_EV_FAILED, 0, 0);
        return;
    }
    convert_t c;
    convert_start(&c, rs, rate);
    int ok = write_capture(r, f, &c, rate);
    ok = fclose(f) == 0 && ok;
    mv_resampler_destroy(rs);
    if (!ok) {
        unlink(path);
        event(r, MV_REC_EV_FAILED, 0, 0);
        note(r, "could not save the recent audio", "");
        return;
    }
    event(r, MV_REC_EV_SAVED, (int)((r->cap_fill + MV_REC_RATE / 2) / MV_REC_RATE), 1);
    note(r, "saved recent audio", base_name(path));
}

/* ---------------------------------------------------------------- replay */

/* The part of an over worth playing: its sound, with a little around it. */
static void span(const over_t *o, uint64_t *from, uint64_t *to) {
    uint64_t oldest = o->length > REPLAY_MAX ? o->length - REPLAY_MAX : 0;
    uint64_t a = o->loud_first > REPLAY_MARGIN ? o->loud_first - REPLAY_MARGIN : 0;
    uint64_t b = o->loud_end + REPLAY_MARGIN;
    if (b > o->length) b = o->length;
    if (a < oldest) a = oldest;
    *from = a;
    *to = b > a ? b : a;
}

/* The last finished transmission; until there is one, the one still coming. */
static const over_t *replayable(const mv_recorder_t *r) {
    if (r->last.loud >= REPLAY_MIN_LOUD) return &r->last;
    if (r->in_over && r->current.loud >= REPLAY_MIN_LOUD) return &r->current;
    return NULL;
}

static void follow_over(mv_recorder_t *r, const mv_rec_block_t *b) {
    uint32_t n = b->n;
    if (b->flags & MV_REC_RX) {
        if (!r->in_over) {
            r->in_over = 1;
            r->current.length = r->current.loud_first = r->current.loud_end = 0;
            r->current.loud = r->current.silent = 0;
        }
        r->over_left = REPLAY_HANG;
    }
    if (!r->in_over) return;
    over_t *o = &r->current;
    int peak = 0;
    for (uint32_t i = 0; i < n; i++) {
        o->s[(o->length + i) % REPLAY_MAX] = b->rx[i];
        int v = b->rx[i] < 0 ? -b->rx[i] : b->rx[i];
        if (v > peak) peak = v;
    }
    if (peak > LOUD) {
        if (!o->loud) o->loud_first = o->length;
        o->loud_end = o->length + n;
        if (o->loud < REPLAY_MAX) o->loud += n;
        o->silent = 0;
    } else if (o->silent < REPLAY_HOLD) {
        o->silent += n;
    }
    o->length += n;
    if (b->flags & MV_REC_RX) {
        if (!o->loud || o->silent < REPLAY_HOLD) return;
    } else if (r->over_left > n) {
        r->over_left -= n;
        return;
    }
    r->in_over = 0;
    if (o->loud >= REPLAY_MIN_LOUD) {
        over_t spare = r->last;
        r->last = r->current;
        r->current = spare;
        r->current.loud = 0;
    }
}

/* Take a copy of what is to be replayed, then feed it to the audio callback. */
static void feed_replay(mv_recorder_t *r) {
    unsigned want = atomic_load(&r->replay_want);
    if (want != r->play_gen) {
        r->play_gen = want;
        r->play_at = r->play_length = 0;
        if (!want) return;
        const over_t *o = replayable(r);
        uint64_t from = 0, to = 0;
        if (o) span(o, &from, &to);
        for (uint64_t i = from; i < to; i++) r->play[i - from] = o->s[i % REPLAY_MAX];
        r->play_length = (uint32_t)(to - from);
        if (!r->play_length) {
            atomic_store(&r->replay_done, want);
            return;
        }
        note(r, "replaying the last transmission", "");
    }
    if (!want || !r->play_length) return;
    uint32_t total = MV_REC_REPLAY_LEAD + r->play_length;
    while (r->play_at < total) {
        uint16_t v = r->play_at < MV_REC_REPLAY_LEAD
                         ? 0 : (uint16_t)r->play[r->play_at - MV_REC_REPLAY_LEAD];
        uint32_t item = (uint32_t)want << 16 | v;
        if (!mv_ring_write(&r->replay, &item, 1)) return;
        r->play_at++;
    }
    atomic_store(&r->replay_done, want);
}

/* ---------------------------------------------------------------- the thread */

static void take_block(mv_recorder_t *r, const mv_rec_block_t *b) {
    int16_t mix[MV_REC_BLOCK];
    for (uint32_t i = 0; i < b->n; i++) {
        int v = b->rx[i] + (r->cfg.outgoing ? b->tx[i] : 0);
        mix[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    follow_over(r, b);
    if (b->flags & MV_REC_CONNECTED) keep(r, mix, b->n, b->node, b->rate);
    if (r->status.recording) live(r, b, mix);
}

static void publish(mv_recorder_t *r) {
    r->status.seconds = r->status.recording ? seconds_written(r) : r->status.seconds;
    const over_t *o = replayable(r);
    r->status.replay_seconds = 0;
    if (o) {
        uint64_t from, to;
        span(o, &from, &to);
        r->status.replay_seconds = (int)((to - from + MV_REC_RATE - 1) / MV_REC_RATE);
    }
    r->status.held_seconds = (int)((r->cap_fill + MV_REC_RATE / 2) / MV_REC_RATE);
    r->status.dropped = atomic_load(&r->dropped);
    unsigned next = atomic_load(&r->status_active) ^ 1u;
    r->status_buf[next] = r->status;
    atomic_store(&r->status_active, next);
}

void mv_recorder_run(mv_recorder_t *r) {
    mv_rec_cfg_t cfg;
    while (mv_ring_read(&r->configs, &cfg, 1)) {
        /* a different mode or length starts on a new file */
        if (cfg.mode != r->cfg.mode || cfg.time_log != r->cfg.time_log ||
            cfg.full_rate != r->cfg.full_rate) {
            finish_wav(r);
            new_segments(r);
        }
        r->cfg = cfg;
        size_capture(r, cfg.capture_min);
    }
    /* commands are read first, so that blocks handed over before a stop are in */
    unsigned record = atomic_load(&r->record_cmd);
    unsigned capture = atomic_load(&r->capture_cmd);
    if (record != r->record_seen && (record & 1u)) start_recording(r);
    mv_rec_block_t b;
    for (int k = 0; k < BLOCKS && mv_ring_read(&r->blocks, &b, 1); k++) take_block(r, &b);
    if (record != r->record_seen) {
        r->record_seen = record;
        if (!(record & 1u)) stop_recording(r, MV_REC_EV_STOPPED);
    }
    if (capture != r->capture_seen) {
        r->capture_seen = capture;
        save_capture(r);
    }
    feed_replay(r);
    publish(r);
}

static void *recorder_main(void *arg) {
    mv_recorder_t *r = arg;
#ifdef __linux__
    struct sched_param sp = {.sched_priority = 0};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    cpu_set_t set; /* core 3 belongs to the SPI driver */
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    CPU_SET(1, &set);
    CPU_SET(2, &set);
    sched_setaffinity(0, sizeof(set), &set);
    pthread_setname_np(pthread_self(), "movestar-rec");
#endif
    while (atomic_load(&r->running)) {
        mv_recorder_run(r);
        struct timespec ts = {0, LOOP_MS * 1000000L};
        nanosleep(&ts, NULL);
    }
    return NULL;
}

/* ---------------------------------------------------------------- interface */

mv_recorder_t *mv_recorder_create(const char *dir, const char *module_dir,
                                  const mv_rec_options_t *options,
                                  void (*log)(const char *msg)) {
    mv_recorder_t *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    snprintf(r->dir, sizeof(r->dir), "%s", dir);
    snprintf(r->module_dir, sizeof(r->module_dir), "%s", module_dir);
    r->floor = options && options->free_floor ? options->free_floor : FREE_FLOOR;
    r->manual = options && options->manual;
    r->log = log;
    r->block_store = calloc(BLOCKS, sizeof(mv_rec_block_t));
    r->held = malloc((size_t)HELD_MAX * sizeof(int16_t));
    r->current.s = malloc((size_t)REPLAY_MAX * sizeof(int16_t));
    r->last.s = malloc((size_t)REPLAY_MAX * sizeof(int16_t));
    r->play = malloc((size_t)REPLAY_MAX * sizeof(int16_t));
    if (!r->block_store || !r->held || !r->current.s || !r->last.s || !r->play) {
        mv_recorder_destroy(r);
        return NULL;
    }
    mv_ring_init(&r->blocks, r->block_store, sizeof(mv_rec_block_t), BLOCKS);
    mv_ring_init(&r->configs, r->config_store, sizeof(mv_rec_cfg_t), CONFIGS);
    mv_ring_init(&r->replay, r->replay_store, sizeof(uint32_t), REPLAY_RING);
    for (int i = 0; i < RATE_COUNT; i++) {
        r->resamplers[i] = mv_resampler_create(MV_REC_RATE, (int)RATES[i].rate, RATES[i].pass,
                                               RATES[i].stop);
        if (!r->resamplers[i]) {
            mv_recorder_destroy(r);
            return NULL;
        }
    }
    mv_rec_defaults(&r->cfg);
    size_capture(r, r->cfg.capture_min);
    publish(r);
    r->made = 1;
    atomic_store(&r->running, true);
    if (!r->manual) {
        r->thread_started = pthread_create(&r->thread, NULL, recorder_main, r) == 0;
        if (!r->thread_started) {
            mv_recorder_destroy(r);
            return NULL;
        }
    }
    return r;
}

void mv_recorder_destroy(mv_recorder_t *r) {
    if (!r) return;
    atomic_store(&r->running, false);
    if (r->thread_started) pthread_join(r->thread, NULL);
    if (r->made) { /* finish what is waiting */
        mv_recorder_run(r);
        stop_recording(r, MV_REC_EV_STOPPED);
    }
    for (int i = 0; i < RATE_COUNT; i++) mv_resampler_destroy(r->resamplers[i]);
    free(r->block_store);
    free(r->held);
    free(r->cap);
    free(r->current.s);
    free(r->last.s);
    free(r->play);
    free(r);
}

void mv_recorder_block(mv_recorder_t *r, const mv_rec_block_t *block) {
    if (!block->n || block->n > MV_REC_BLOCK) return;
    if (!mv_ring_write(&r->blocks, block, 1)) atomic_fetch_add(&r->dropped, 1);
}

int mv_recorder_configure(mv_recorder_t *r, const mv_rec_cfg_t *cfg) {
    return (int)mv_ring_write(&r->configs, cfg, 1);
}

void mv_recorder_record(mv_recorder_t *r, int on) {
    atomic_store(&r->record_cmd, ++r->record_seq << 1 | (on ? 1u : 0u));
}

void mv_recorder_capture(mv_recorder_t *r) { atomic_fetch_add(&r->capture_cmd, 1); }

void mv_recorder_replay(mv_recorder_t *r) {
    if (atomic_load(&r->replay_want)) {
        atomic_store(&r->replay_want, 0);
        return;
    }
    r->replay_gen = r->replay_gen >= 0xFFFF ? 1 : r->replay_gen + 1;
    atomic_store(&r->replay_want, r->replay_gen);
}

void mv_recorder_replay_stop(mv_recorder_t *r) { atomic_store(&r->replay_want, 0); }

int mv_recorder_replaying(mv_recorder_t *r) { return atomic_load(&r->replay_want) != 0; }

int mv_recorder_replay_read(mv_recorder_t *r, int16_t *mono, int frames) {
    unsigned want = atomic_load(&r->replay_want);
    /* done is read before the ring, so an empty ring then means finished */
    int done = want && atomic_load(&r->replay_done) == want;
    int got = 0;
    uint32_t item;
    /* anything left from an earlier replay is thrown away, a block at a time */
    for (int spare = REPLAY_RING;
         (got < frames || !want) && spare && mv_ring_read(&r->replay, &item, 1);) {
        if (want && item >> 16 == want) mono[got++] = (int16_t)(uint16_t)item;
        else spare--;
    }
    if (done && !got && frames) {
        unsigned expected = want;
        atomic_compare_exchange_strong(&r->replay_want, &expected, 0);
    }
    return got;
}

void mv_recorder_status(mv_recorder_t *r, mv_rec_status_t *out) {
    *out = r->status_buf[atomic_load(&r->status_active)];
    out->replaying = mv_recorder_replaying(r);
}
