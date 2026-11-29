#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"

#include "dialer.h"
#include "iax2.h"
#include "jitter.h"
#include "limiter.h"
#include "resample.h"
#include "resolve.h"
#include "ring.h"
#include "ulaw.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MOVE_RATE 44100
#define NODE_RATE 8000
#define PASS_HZ 3600.0
#define STOP_HZ 4000.0 /* nothing from here up reaches an 8 kHz codec */
#define LIMIT_DBFS (-5.0) /* transmit ceiling; deliberately not a setting */

#define LOOP_MS 5
#define RT_PRIORITY 10
#define MIC_BLOCKS 256      /* ~0.7 s */
#define SPEAKER_SAMPLES 8192
#define SPEAKER_TARGET 1764 /* 40 ms kept ready for the audio callback */
#define RX_SILENCE_MS 1000
#define HANGUP_WAIT_MS 400
#define LOG_LINES 64

typedef struct {
    int16_t s[MV_BLOCK_MAX];
    uint16_t n, end;
} mic_block_t;

typedef struct {
    char text[200];
} log_line_t;

struct mv_engine {
    char module_dir[512];
    void (*log)(const char *msg);
    pthread_t thread, jobs;
    int thread_started, jobs_started;
    atomic_bool running, cancel;

    /* audio callback -> engine. command: sequence in the high half, node number
     * (0 = disconnect) in the low half. */
    _Atomic uint64_t command;
    uint32_t command_seq;
    mv_ring_t mic, speaker;
    mic_block_t mic_store[MIC_BLOCKS];
    int16_t speaker_store[SPEAKER_SAMPLES];

    /* engine -> audio callback */
    atomic_int ready;
    mv_status_t status_buf[2];
    atomic_uint status_active;

    /* engine -> job thread and back */
    pthread_mutex_t job_lock;
    unsigned job_gen, job_taken, result_gen;
    char job_node[16];
    int result_ready, result_ok;
    mv_dial_info_t result;
    uint16_t result_call;
    char result_error[96];

    mv_ring_t logs;
    log_line_t log_store[LOG_LINES];

    /* engine thread only */
    mv_iax_t iax;
    int sock;
    unsigned gen;
    mv_status_t status;
    int status_dirty;
    mv_jitter_t jitter;
    mv_resampler_t *down, *up;
    mv_limiter_t limiter;
    float ceiling;
    float tx_pending[MV_FRAME_SAMPLES];
    int tx_fill, in_over;
    uint64_t last_voice_ms;
    int playing;
    unsigned long tx_frames, rx_frames;
};

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void thread_setup(const char *name, int realtime) {
#ifdef __linux__
    struct sched_param sp = {.sched_priority = 0};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    cpu_set_t set; /* core 3 belongs to the SPI driver */
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    CPU_SET(1, &set);
    CPU_SET(2, &set);
    sched_setaffinity(0, sizeof(set), &set);
    pthread_setname_np(pthread_self(), name);
    if (realtime) {
        /* below Move's audio threads (70) */
        sp.sched_priority = RT_PRIORITY;
        sched_setscheduler(0, SCHED_FIFO, &sp);
    }
#else
    (void)name;
    (void)realtime;
#endif
}

/* Engine thread: queue a line for the job thread, which may touch files. */
static void elog(mv_engine_t *e, const char *fmt, ...) {
    log_line_t line;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line.text, sizeof(line.text), fmt, ap);
    va_end(ap);
    mv_ring_write(&e->logs, &line, 1);
}

static void flush_logs(mv_engine_t *e) {
    log_line_t line;
    while (mv_ring_read(&e->logs, &line, 1)) e->log(line.text);
}

/* ---------------------------------------------------------------- job thread */

static uint16_t random_call_number(void) {
    uint16_t v = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        if (read(fd, &v, sizeof(v)) != (ssize_t)sizeof(v)) v = 0;
        close(fd);
    }
    if (!(v & 0x7FFF)) v = (uint16_t)(now_ms() | 1);
    return v & 0x7FFF ? v & 0x7FFF : 1;
}

static void *job_main(void *arg) {
    mv_engine_t *e = arg;
    thread_setup("movestar-job", 0);
    while (atomic_load(&e->running)) {
        flush_logs(e);
        char node[16];
        unsigned gen = 0;
        pthread_mutex_lock(&e->job_lock);
        if (e->job_gen != e->job_taken) {
            gen = e->job_taken = e->job_gen;
            memcpy(node, e->job_node, sizeof(node));
            atomic_store(&e->cancel, false);
        }
        pthread_mutex_unlock(&e->job_lock);
        if (!gen || !atomic_load(&e->running)) {
            struct timespec ts = {0, 20 * 1000000L};
            nanosleep(&ts, NULL);
            continue;
        }
        mv_dial_info_t info;
        char err[96] = "";
        int ok = mv_dial_prepare(e->module_dir, node, &e->cancel, &info, err, sizeof(err), e->log);
        uint16_t call = random_call_number();
        pthread_mutex_lock(&e->job_lock);
        e->result_gen = gen;
        e->result_ok = ok;
        e->result = info;
        e->result_call = call;
        memcpy(e->result_error, err, sizeof(err));
        e->result_ready = 1;
        pthread_mutex_unlock(&e->job_lock);
        volatile char *wipe = info.token;
        for (size_t i = 0; i < sizeof(info.token); i++) wipe[i] = 0;
    }
    flush_logs(e);
    return NULL;
}

/* ------------------------------------------------------------- engine thread */

static void publish(mv_engine_t *e) {
    unsigned next = atomic_load(&e->status_active) ^ 1u;
    e->status.tx_frames = e->tx_frames;
    e->status.rx_frames = e->rx_frames;
    e->status_buf[next] = e->status;
    atomic_store(&e->status_active, next);
}

static void set_link(mv_engine_t *e, mv_link_t link, const char *message) {
    if (e->status.link == link && strcmp(e->status.message, message) == 0) return;
    e->status.link = link;
    snprintf(e->status.message, sizeof(e->status.message), "%s", message);
    e->status.event++;
    e->status_dirty = 1;
}

static void on_send(void *ctx, const uint8_t *data, size_t len) {
    mv_engine_t *e = ctx;
    if (e->sock >= 0) (void)!send(e->sock, data, len, 0);
}

static void on_voice(void *ctx, uint32_t ts, const uint8_t *ulaw, size_t len) {
    mv_engine_t *e = ctx;
    uint64_t now = now_ms();
    mv_jitter_put(&e->jitter, ts, ulaw, len, now);
    e->last_voice_ms = now;
    e->rx_frames++;
    if (!e->status.rx) e->status.rx = 1, e->status_dirty = 1;
}

static void end_remote_over(mv_engine_t *e) {
    mv_jitter_end(&e->jitter);
    if (e->status.rx) e->status.rx = 0, e->status_dirty = 1;
}

static void on_remote_key(void *ctx, int keyed) {
    if (!keyed) end_remote_over(ctx);
}

static void on_text(void *ctx, const char *text) {
    mv_engine_t *e = ctx;
    if (strcmp(text, "!!DISCONNECT!!") == 0) elog(e, "node announced a disconnect");
}

static void close_call(mv_engine_t *e) {
    if (e->sock >= 0) close(e->sock);
    e->sock = -1;
    atomic_store(&e->ready, 0);
    e->status.ready = 0;
    e->in_over = 0;
    e->tx_fill = 0;
    end_remote_over(e);
}

/* The call is over: record why and go idle. */
static void call_ended(mv_engine_t *e) {
    elog(e, "call ended: %s (failed %d; packets sent %lu, received %lu, resent %lu; "
            "audio frames sent %lu, received %lu; late %u, concealed %u, skipped %u)",
         e->iax.reason, e->iax.failed, e->iax.tx_packets, e->iax.rx_packets,
         e->iax.retransmits, e->tx_frames, e->rx_frames, e->jitter.late, e->jitter.concealed,
         e->jitter.skipped);
    e->status.failed = e->iax.failed;
    close_call(e);
    set_link(e, MV_LINK_IDLE, e->iax.reason);
    e->iax.state = MV_IAX_IDLE;
}

static int call_active(const mv_engine_t *e) {
    return e->iax.state != MV_IAX_IDLE && e->iax.state != MV_IAX_ENDED;
}

/* Hang up and wait briefly for the node to acknowledge. */
static void hang_up_now(mv_engine_t *e) {
    if (!call_active(e)) return;
    mv_iax_hangup(&e->iax, now_ms());
    uint64_t until = now_ms() + HANGUP_WAIT_MS;
    while (call_active(e) && now_ms() < until) {
        struct pollfd pf = {e->sock, POLLIN, 0};
        poll(&pf, 1, LOOP_MS);
        uint8_t buf[2048];
        ssize_t n;
        while ((n = recv(e->sock, buf, sizeof(buf), 0)) > 0)
            mv_iax_input(&e->iax, buf, (size_t)n, now_ms());
        mv_iax_tick(&e->iax, now_ms());
    }
    if (call_active(e)) e->iax.state = MV_IAX_ENDED;
    call_ended(e);
}

static void request_dial(mv_engine_t *e, const char *node) {
    atomic_store(&e->cancel, true); /* abandon any login in progress */
    pthread_mutex_lock(&e->job_lock);
    e->gen = ++e->job_gen;
    snprintf(e->job_node, sizeof(e->job_node), "%s", node);
    e->result_ready = 0;
    pthread_mutex_unlock(&e->job_lock);
}

static void handle_command(mv_engine_t *e, uint32_t node) {
    int busy = call_active(e) || e->status.link != MV_LINK_IDLE;
    hang_up_now(e);
    if (!node) {
        atomic_store(&e->cancel, true);
        e->gen = 0; /* ignore a login that finishes later */
        if (busy) {
            e->status.failed = 0;
            set_link(e, MV_LINK_IDLE, "Disconnected");
        }
        return;
    }
    char text[16];
    snprintf(text, sizeof(text), "%u", node);
    snprintf(e->status.node, sizeof(e->status.node), "%s", text);
    e->status.failed = 0;
    e->status.event++; /* a new attempt, even if the state looks the same */
    e->status_dirty = 1;
    elog(e, "connect to %s requested", text);
    set_link(e, MV_LINK_PREPARING, "");
    request_dial(e, text);
}

static void fail_dial(mv_engine_t *e, const char *why) {
    e->status.failed = 1;
    set_link(e, MV_LINK_IDLE, why);
}

static void place_call(mv_engine_t *e, mv_dial_info_t *info, uint16_t source_call) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(info->port);
    if (inet_pton(AF_INET, info->address, &addr.sin_addr) != 1) {
        fail_dial(e, "Bad node address");
        return;
    }
    e->sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (e->sock < 0 || fcntl(e->sock, F_SETFL, O_NONBLOCK) != 0 ||
        connect(e->sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close_call(e);
        fail_dial(e, "Network error");
        return;
    }
    fcntl(e->sock, F_SETFD, FD_CLOEXEC);
    mv_jitter_reset(&e->jitter);
    e->jitter.late = e->jitter.concealed = e->jitter.skipped = 0;
    mv_resampler_reset(e->up);
    e->playing = 0;
    e->tx_frames = e->rx_frames = 0;
    mv_iax_dial_t d = {e->status.node, info->callsign, info->token, MV_IAX_USER, MV_IAX_SECRET,
                       source_call};
    set_link(e, MV_LINK_CALLING, "");
    if (!mv_iax_dial(&e->iax, &d, now_ms())) {
        close_call(e);
        fail_dial(e, "Could not place the call");
        e->iax.state = MV_IAX_IDLE;
    }
}

static void take_result(mv_engine_t *e) {
    if (e->status.link != MV_LINK_PREPARING) return;
    mv_dial_info_t info;
    char err[96];
    int have = 0, ok = 0;
    uint16_t call = 0;
    if (pthread_mutex_trylock(&e->job_lock) != 0) return;
    if (e->result_ready && e->result_gen == e->gen) {
        have = 1;
        ok = e->result_ok;
        info = e->result;
        call = e->result_call;
        memcpy(err, e->result_error, sizeof(err));
        e->result_ready = 0;
        memset(&e->result, 0, sizeof(e->result));
    }
    pthread_mutex_unlock(&e->job_lock);
    if (!have) return;
    if (ok) place_call(e, &info, call);
    else fail_dial(e, err);
    volatile char *wipe = info.token; /* used once */
    for (size_t i = 0; i < sizeof(info.token); i++) wipe[i] = 0;
}

/* Send whole frames from `n` samples at 8 kHz: limit, encode, transmit. */
static void send_audio(mv_engine_t *e, float *x, size_t n, uint64_t now) {
    mv_limiter_process(&e->limiter, x, x, n);
    for (size_t i = 0; i < n; i++) {
        e->tx_pending[e->tx_fill++] = x[i];
        if (e->tx_fill < MV_FRAME_SAMPLES) continue;
        uint8_t frame[MV_FRAME_SAMPLES];
        for (int k = 0; k < MV_FRAME_SAMPLES; k++) {
            float v = e->tx_pending[k];
            /* last guard: no encoded level above the ceiling */
            if (v > e->ceiling) v = e->ceiling;
            if (v < -e->ceiling) v = -e->ceiling;
            frame[k] = mv_ulaw_encode((int16_t)lrintf(v));
        }
        mv_iax_voice(&e->iax, frame, now);
        e->tx_frames++;
        e->tx_fill = 0;
    }
}

static void finish_over(mv_engine_t *e, uint64_t now) {
    float zero[1024] = {0}, out[256];
    /* push the filter and limiter tails through, then fill the last frame */
    size_t tail = mv_resampler_tail(e->down);
    while (tail) {
        size_t chunk = tail < MV_BLOCK_MAX ? tail : MV_BLOCK_MAX;
        size_t got = mv_resampler_process(e->down, zero, chunk, out);
        send_audio(e, out, got, now);
        tail -= chunk;
    }
    memset(out, 0, sizeof(out));
    send_audio(e, out, MV_LIMITER_LOOKAHEAD, now);
    if (e->tx_fill) {
        size_t pad = (size_t)(MV_FRAME_SAMPLES - e->tx_fill);
        memset(out, 0, sizeof(out));
        send_audio(e, out, pad, now);
    }
    mv_iax_unkey(&e->iax, now);
    e->in_over = 0;
}

static void transmit(mv_engine_t *e, uint64_t now) {
    mic_block_t b;
    while (mv_ring_read(&e->mic, &b, 1)) {
        if (!mv_iax_ready(&e->iax, now)) {
            e->in_over = 0;
            continue;
        }
        if (b.end) {
            if (e->in_over) finish_over(e, now);
            continue;
        }
        if (!e->in_over) {
            e->in_over = 1;
            e->tx_fill = 0;
            mv_resampler_reset(e->down);
            mv_limiter_reset(&e->limiter);
            mv_iax_key(&e->iax, now);
        }
        float in[MV_BLOCK_MAX], out[MV_BLOCK_MAX];
        for (int i = 0; i < b.n; i++) in[i] = b.s[i];
        size_t got = mv_resampler_process(e->down, in, b.n, out);
        send_audio(e, out, got, now);
    }
}

/* Keep a short run of received audio ready; the audio callback consuming it is
 * what clocks playout. */
#define PLAY_SAMPLES (MV_FRAME_SAMPLES * MOVE_RATE / NODE_RATE + 2)

static void speak_samples(mv_engine_t *e, const float *in, size_t n) {
    float out[PLAY_SAMPLES];
    int16_t pcm[PLAY_SAMPLES];
    size_t got = mv_resampler_process(e->up, in, n, out);
    for (size_t i = 0; i < got; i++) {
        float v = out[i] > 32767.0f ? 32767.0f : out[i] < -32768.0f ? -32768.0f : out[i];
        pcm[i] = (int16_t)lrintf(v);
    }
    mv_ring_write(&e->speaker, pcm, (uint32_t)got);
}

static void play(mv_engine_t *e, uint64_t now) {
    uint8_t frame[MV_FRAME_SAMPLES];
    float in[MV_FRAME_SAMPLES];
    while (mv_ring_count(&e->speaker) < SPEAKER_TARGET) {
        if (!mv_jitter_get(&e->jitter, frame, now)) {
            if (e->playing && e->jitter.state == MV_JB_IDLE) {
                /* let the end of the over out of the filter */
                memset(in, 0, sizeof(in));
                size_t tail = mv_resampler_tail(e->up);
                speak_samples(e, in, tail < MV_FRAME_SAMPLES ? tail : MV_FRAME_SAMPLES);
                e->playing = 0;
            }
            return;
        }
        for (int i = 0; i < MV_FRAME_SAMPLES; i++) in[i] = mv_ulaw_decode(frame[i]);
        speak_samples(e, in, MV_FRAME_SAMPLES);
        e->playing = 1;
    }
}

static void *engine_main(void *arg) {
    mv_engine_t *e = arg;
    thread_setup("movestar-eng", 1);
#ifdef __linux__
    if (sched_getscheduler(0) != SCHED_FIFO)
        elog(e, "realtime scheduling not available; running at normal priority");
#endif
    uint64_t command = 0;
    while (atomic_load(&e->running)) {
        struct pollfd pf = {e->sock, POLLIN, 0};
        poll(&pf, e->sock >= 0 ? 1 : 0, LOOP_MS);
        if (e->sock >= 0 && (pf.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            /* a realtime thread must never spin on a socket stuck in error */
            struct timespec ts = {0, LOOP_MS * 1000000L};
            nanosleep(&ts, NULL);
        }

        uint64_t c = atomic_load(&e->command);
        if (c != command) {
            command = c;
            handle_command(e, (uint32_t)c);
        }
        take_result(e);

        uint64_t now = now_ms();
        if (call_active(e)) {
            uint8_t buf[2048];
            ssize_t n;
            /* bounded, so a flood cannot starve the audio */
            for (int k = 0; k < 64 && (n = recv(e->sock, buf, sizeof(buf), 0)) > 0; k++)
                mv_iax_input(&e->iax, buf, (size_t)n, now);
            mv_iax_tick(&e->iax, now);
        }
        if (e->iax.state == MV_IAX_ENDED) {
            call_ended(e);
        } else if (call_active(e)) {
            if (e->iax.state == MV_IAX_ACCEPTED) set_link(e, MV_LINK_ACCEPTED, "");
            if (e->iax.state == MV_IAX_UP) set_link(e, MV_LINK_UP, "");
        }

        int ready = mv_iax_ready(&e->iax, now);
        if (ready != e->status.ready) {
            e->status.ready = ready;
            e->status_dirty = 1;
            if (ready) elog(e, "connected to %s", e->status.node);
        }
        transmit(e, now);
        if (e->status.rx && now - e->last_voice_ms > RX_SILENCE_MS) end_remote_over(e);
        play(e, now);

        if (e->status_dirty || e->status.tx_frames != e->tx_frames) {
            e->status_dirty = 0;
            publish(e);
        }
        atomic_store(&e->ready, ready);
    }
    hang_up_now(e);
    publish(e);
    return NULL;
}

/* ------------------------------------------------------------------ interface */

mv_engine_t *mv_engine_create(const char *module_dir, void (*log)(const char *msg)) {
    mv_engine_t *e = calloc(1, sizeof(*e));
    if (!e) return NULL;
    snprintf(e->module_dir, sizeof(e->module_dir), "%s", module_dir);
    e->log = log;
    e->sock = -1;
    mv_ring_init(&e->mic, e->mic_store, sizeof(mic_block_t), MIC_BLOCKS);
    mv_ring_init(&e->speaker, e->speaker_store, sizeof(int16_t), SPEAKER_SAMPLES);
    mv_ring_init(&e->logs, e->log_store, sizeof(log_line_t), LOG_LINES);
    mv_iax_callbacks_t cb = {e, on_send, on_voice, on_remote_key, on_text};
    mv_iax_init(&e->iax, &cb);
    mv_jitter_reset(&e->jitter);
    e->down = mv_resampler_create(MOVE_RATE, NODE_RATE, PASS_HZ, STOP_HZ);
    e->up = mv_resampler_create(NODE_RATE, MOVE_RATE, PASS_HZ, STOP_HZ);
    e->ceiling = mv_ulaw_level_at_or_below(32768.0 * pow(10.0, LIMIT_DBFS / 20.0));
    mv_limiter_init(&e->limiter, e->ceiling, NODE_RATE);

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
#ifdef __linux__
    pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
#endif
    pthread_mutex_init(&e->job_lock, &attr);
    pthread_mutexattr_destroy(&attr);

    atomic_store(&e->running, true);
    if (e->down && e->up) {
        e->jobs_started = pthread_create(&e->jobs, NULL, job_main, e) == 0;
        e->thread_started = pthread_create(&e->thread, NULL, engine_main, e) == 0;
    }
    if (!e->jobs_started || !e->thread_started) {
        mv_engine_destroy(e);
        return NULL;
    }
    return e;
}

void mv_engine_destroy(mv_engine_t *e) {
    if (!e) return;
    atomic_store(&e->running, false);
    atomic_store(&e->cancel, true);
    /* Every wait in both threads is bounded, so these joins finish. No thread
     * may outlive the dlclose that follows. */
    if (e->thread_started) pthread_join(e->thread, NULL);
    if (e->jobs_started) pthread_join(e->jobs, NULL);
    flush_logs(e);
    if (e->sock >= 0) close(e->sock);
    mv_resampler_destroy(e->down);
    mv_resampler_destroy(e->up);
    pthread_mutex_destroy(&e->job_lock);
    memset(&e->result, 0, sizeof(e->result));
    free(e);
}

static void command(mv_engine_t *e, uint32_t node) {
    atomic_store(&e->command, ((uint64_t)++e->command_seq << 32) | node);
}

void mv_engine_connect(mv_engine_t *e, const char *node) {
    if (!mv_node_number_valid(node) || node[0] == '0') return;
    uint32_t n = 0;
    for (; *node; node++) n = n * 10 + (uint32_t)(*node - '0');
    command(e, n);
}

void mv_engine_disconnect(mv_engine_t *e) { command(e, 0); }

void mv_engine_mic(mv_engine_t *e, const int16_t *mono, int frames) {
    mic_block_t b;
    if (frames > MV_BLOCK_MAX) frames = MV_BLOCK_MAX;
    memcpy(b.s, mono, (size_t)frames * sizeof(int16_t));
    b.n = (uint16_t)frames;
    b.end = 0;
    /* keep one slot free so the end mark can always be queued */
    if (mv_ring_count(&e->mic) < MIC_BLOCKS - 1) mv_ring_write(&e->mic, &b, 1);
}

void mv_engine_mic_end(mv_engine_t *e) {
    mic_block_t b = {{0}, 0, 1};
    mv_ring_write(&e->mic, &b, 1);
}

void mv_engine_speaker(mv_engine_t *e, int16_t *mono, int frames) {
    uint32_t got = mv_ring_read(&e->speaker, mono, (uint32_t)frames);
    memset(mono + got, 0, ((size_t)frames - got) * sizeof(int16_t));
}

int mv_engine_ready(const mv_engine_t *e) { return atomic_load(&((mv_engine_t *)e)->ready); }

void mv_engine_status(mv_engine_t *e, mv_status_t *out) {
    *out = e->status_buf[atomic_load(&e->status_active)];
}
