#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "engine.h"
#include "board.h"

#include "choice.h"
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
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MOVE_RATE 44100
#define WORK_RATE 48000 /* everything between the Move and the codec */
#define LIMIT_DBFS (-5.0) /* transmit ceiling; deliberately not a setting */

/* Filter edges, Hz: flat to the first, 80 dB down from the second. The first
 * pair is also the band limit for Opus. */
#define FULL_PASS 20000.0
#define FULL_STOP 22050.0
#define WIDE_PASS 7200.0 /* 16 kHz codecs: nothing from 8 kHz up */
#define WIDE_STOP 8000.0
#define NARROW_PASS 3600.0 /* 8 kHz codecs: nothing from 4 kHz up */
#define NARROW_STOP 4000.0

#define CHUNK 160       /* codec-rate samples resampled at a time */
#define DECODE_MAX 5760 /* 120 ms at 48 kHz */
#define TOKEN_SPACING_MS 1100 /* ASL002 allows one token a second */

#define LOOP_MS 5
#define RT_PRIORITY 10
#define MIC_BLOCKS 256      /* ~0.7 s */
#define SPEAKER_SAMPLES 8192
#define SPEAKER_TARGET 1764 /* 40 ms kept ready for the audio callback */
#define RX_SILENCE_MS 1000
#define HANGUP_WAIT_MS 400
#define LOG_LINES 64
#define DTMF_QUEUE 32
#define STATS_MS 250
#define LOAD_WINDOW_MS 2000
#define PROC_QUEUE 4
#define SIDE_SAMPLES 4096
#define SIDE_PREBUFFER 441 /* 10 ms, to ride out the engine's 5 ms rhythm */
#define FLUSH_PASSES 3     /* 20 ms of silence each, after a received over */
#define IP_UDP_HEADERS 28

typedef struct {
    int16_t s[MV_BLOCK_MAX];
    uint16_t n, end, why, replay;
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
    _Atomic uint32_t codecs; /* the user's list, packed */
    atomic_int rx_active;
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
    uint32_t job_codecs, job_refused;
    int job_refused_last;               /* codec the node just refused, or -1 */
    char accepted_node[16];             /* to forget a stale refusal */
    int accepted_codec;
    int result_ready, result_ok, result_codec;
    mv_dial_info_t result;
    uint16_t result_call;
    char result_error[96];

    mv_ring_t logs;
    log_line_t log_store[LOG_LINES];

    /* link list, talker queries, DTMF and statistics */
    mv_ring_t dtmf;
    char dtmf_store[DTMF_QUEUE];
    atomic_uint who_wanted;
    mv_board_t links, who, message;
    char links_text[MV_LINKS_MAX], who_text[MV_WHO_TEXT_MAX];
    char message_text[MV_MESSAGE_MAX];
    unsigned messages; /* received since the engine began */
    mv_stats_t stats_buf[2];
    atomic_uint stats_active;
    /* engine thread only */
    char callsign[16];
    unsigned dtmf_seq, who_id;
    uint64_t who_until, who_last, stats_at, ready_since;
    struct {
        char node[16];
        int keyed;
        unsigned long seconds;
    } answer[MV_WHO_MAX];
    int answers;
    uint64_t audio_up, audio_down, total_up, total_down, tx_total_frames;
    uint8_t datagram[MV_IAX_MAX_DATAGRAM];

    /* optional processing, sidetone and the transmitted audio for recording */
    mv_ring_t proc, side, sent;
    mv_proc_cfg_t proc_store[PROC_QUEUE];
    int16_t side_store[SIDE_SAMPLES], sent_store[SIDE_SAMPLES];
    int side_playing, sent_playing; /* audio callback only */
    _Atomic uint64_t connected; /* codec rate << 32 | node, 0 while not */
    /* engine thread only */
    mv_chain_t *tx_chain, *rx_chain;
    mv_resampler_t *side_from8, *side_from16, *side_out;
    int sidetone;
    uint64_t cpu_mark_us, wall_mark_ms, call_cpu_us;
    int load_permille, busiest_permille, peak_us;

    /* engine thread only */
    mv_iax_t iax;
    int sock;
    unsigned gen;
    mv_status_t status;
    int status_dirty;
    mv_jitter_t jitter;
    mv_codec_t *codecs_ready[MV_CODEC_COUNT];
    int codec; /* of the current call */
    uint32_t refused; /* by this node, this attempt */
    /* mic: 44.1k -> 48k -> codec rate; speaker: codec rate -> 48k -> 44.1k */
    mv_resampler_t *tx_in, *tx_to16, *tx_to8, *rx_from16, *rx_from8, *rx_out;
    mv_limiter_t limiter;
    float ceiling;
    int16_t tx_pending[MV_CODEC_MAX_FRAME];
    int tx_fill, in_over;
    int over_replay; /* the transmission under way is a replay */
    uint32_t over_frames;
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

/* CPU time this thread has used, in microseconds. */
static uint64_t cpu_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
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

/* Sleep, unless cancelled. */
static int pause_ms(mv_engine_t *e, uint64_t ms) {
    for (uint64_t until = now_ms() + ms; now_ms() < until;) {
        if (atomic_load(&e->cancel)) return 0;
        struct timespec ts = {0, 10 * 1000000L};
        nanosleep(&ts, NULL);
    }
    return 1;
}

static void *job_main(void *arg) {
    mv_engine_t *e = arg;
    thread_setup("movestar-job", 0);
    char memory[600], state_dir[560];
    snprintf(state_dir, sizeof(state_dir), "%s/state", e->module_dir);
    snprintf(memory, sizeof(memory), "%s/refused-codecs", state_dir);
    uint64_t last_token_ms = 0;

    while (atomic_load(&e->running)) {
        flush_logs(e);
        char node[16], accepted_node[16] = "";
        unsigned gen = 0;
        uint32_t wanted = 0, refused = 0;
        int refused_last = -1, accepted_codec = 0;
        pthread_mutex_lock(&e->job_lock);
        if (e->job_gen != e->job_taken) {
            gen = e->job_taken = e->job_gen;
            memcpy(node, e->job_node, sizeof(node));
            wanted = e->job_codecs;
            refused = e->job_refused;
            refused_last = e->job_refused_last;
            atomic_store(&e->cancel, false);
        }
        if (e->accepted_node[0]) {
            memcpy(accepted_node, e->accepted_node, sizeof(accepted_node));
            accepted_codec = e->accepted_codec;
            e->accepted_node[0] = '\0';
        }
        pthread_mutex_unlock(&e->job_lock);

        if (accepted_node[0])
            mv_refusals_clear(memory, accepted_node, (mv_codec_id_t)accepted_codec, time(NULL));
        if (!gen || !atomic_load(&e->running)) {
            struct timespec ts = {0, 20 * 1000000L};
            nanosleep(&ts, NULL);
            continue;
        }

        mv_dial_info_t info;
        memset(&info, 0, sizeof(info));
        char err[96] = "";
        int ok = 0;
        mkdir(state_dir, 0700);
        if (refused_last >= 0)
            mv_refusals_add(memory, node, (mv_codec_id_t)refused_last, time(NULL));
        mv_codec_list_t list = mv_codec_list_unpack(wanted);
        int codec = mv_choose_codec(&list, refused, mv_refusals_load(memory, node, time(NULL)));
        if (codec < 0) {
            snprintf(err, sizeof(err), "Node accepts none of your codecs");
        } else {
            uint64_t since = now_ms() - last_token_ms;
            if (last_token_ms && since < TOKEN_SPACING_MS &&
                !pause_ms(e, TOKEN_SPACING_MS - since)) {
                snprintf(err, sizeof(err), "Cancelled");
            } else {
                ok = mv_dial_prepare(e->module_dir, node, &e->cancel, &info, err, sizeof(err),
                                     e->log);
                last_token_ms = now_ms();
            }
        }
        uint16_t call = random_call_number();
        pthread_mutex_lock(&e->job_lock);
        e->result_gen = gen;
        e->result_ok = ok;
        e->result_codec = codec;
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

static void on_voice(void *ctx, uint32_t ts, const uint8_t *data, size_t len) {
    mv_engine_t *e = ctx;
    uint64_t now = now_ms();
    int ms = mv_codec_duration_ms((mv_codec_id_t)e->codec, data, len);
    if (!ms) return;
    mv_jitter_put(&e->jitter, ts, data, len, ms, now);
    e->last_voice_ms = now;
    e->rx_frames++;
    e->audio_down += len;
    if (!e->status.rx) e->status.rx = 1, e->status_dirty = 1;
}

static void end_remote_over(mv_engine_t *e) {
    mv_jitter_end(&e->jitter);
    if (e->status.rx) e->status.rx = 0, e->status_dirty = 1;
}

static void on_remote_key(void *ctx, int keyed) {
    if (!keyed) end_remote_over(ctx);
}

/* "K <asker> <node> <keyed> <seconds since keyed>", in answer to our query. */
static void on_keyed_answer(mv_engine_t *e, const char *text) {
    char asker[16], node[16];
    int keyed;
    unsigned long seconds;
    if (!e->who_until ||
        sscanf(text, "K %15s %15s %d %lu", asker, node, &keyed, &seconds) != 4 ||
        strcasecmp(asker, e->callsign) != 0 || strspn(node, "0123456789") != strlen(node))
        return;
    int at = -1;
    for (int i = 0; i < e->answers && at < 0; i++)
        if (strcmp(e->answer[i].node, node) == 0) at = i;
    if (at < 0 && e->answers < MV_WHO_MAX) at = e->answers++;
    if (at < 0) {
        /* full: keep those heard most recently */
        int worst = 0;
        for (int i = 1; i < e->answers; i++)
            if (!e->answer[i].keyed && (e->answer[worst].keyed ||
                                        e->answer[i].seconds > e->answer[worst].seconds))
                worst = i;
        if (e->answer[worst].keyed || (!keyed && seconds >= e->answer[worst].seconds)) return;
        at = worst;
    }
    snprintf(e->answer[at].node, sizeof(e->answer[at].node), "%s", node);
    e->answer[at].keyed = keyed != 0;
    e->answer[at].seconds = seconds > 9999999 ? 9999999 : seconds;
}

/* "M <from> <to> <text>". A node passes these along to every link, so only
 * those for us, or for everyone ("0"), are kept. */
static void on_message(mv_engine_t *e, const char *text) {
    char from[16], to[16];
    int at = 0;
    if (sscanf(text, "M %15s %15s %n", from, to, &at) != 2 || !at || !text[at]) return;
    if (strcmp(to, "0") != 0 && strcasecmp(to, e->callsign) != 0) return;
    char out[MV_MESSAGE_MAX];
    /* the count makes the same words sent twice count as two messages */
    int n = snprintf(out, sizeof(out), "%u|%s|%s", ++e->messages, from, text + at);
    if (n < 0) return;
    for (char *c = out; *c; c++)
        if ((unsigned char)*c < 32 || *c == 127) *c = ' ';
    mv_board_write(&e->message, out);
}

static void on_text(void *ctx, const char *text) {
    mv_engine_t *e = ctx;
    if (text[0] == 'L' && (text[1] == ' ' || text[1] == '\0'))
        mv_board_write(&e->links, text[1] ? text + 2 : "");
    else if (text[0] == 'K' && text[1] == ' ')
        on_keyed_answer(e, text);
    else if (text[0] == 'M' && text[1] == ' ')
        on_message(e, text);
    else if (strcmp(text, "!!DISCONNECT!!") == 0)
        elog(e, "node announced a disconnect");
}

static void close_call(mv_engine_t *e) {
    if (e->sock >= 0) close(e->sock);
    e->sock = -1;
    atomic_store(&e->ready, 0);
    atomic_store(&e->connected, 0);
    e->status.ready = 0;
    e->status.codec = -1;
    e->in_over = 0;
    e->tx_fill = 0;
    end_remote_over(e);
    mv_board_write(&e->links, "");
    mv_board_write(&e->message, "");
}

static void publish_stats(mv_engine_t *e, uint64_t now) {
    unsigned next = atomic_load(&e->stats_active) ^ 1u;
    mv_stats_t *s = &e->stats_buf[next];
    const mv_iax_t *c = &e->iax;
    s->audio_up = e->audio_up;
    s->audio_down = e->audio_down;
    s->wire_up = c->tx_bytes + (uint64_t)c->tx_packets * IP_UDP_HEADERS;
    s->wire_down = c->rx_bytes + (uint64_t)c->rx_packets * IP_UDP_HEADERS;
    /* a call that has ended is already in the totals */
    int live = c->state != MV_IAX_IDLE;
    s->total_up = e->total_up + (live ? s->wire_up : 0);
    s->total_down = e->total_down + (live ? s->wire_down : 0);
    s->packets_up = c->tx_packets;
    s->packets_down = c->rx_packets;
    s->resent = c->retransmits;
    s->frames_down = e->rx_frames;
    s->late = e->jitter.late;
    s->lost = e->jitter.concealed;
    s->skipped = e->jitter.skipped;
    s->rtt_ms = c->rtt_ms;
    if (e->ready_since) s->seconds = (int)((now - e->ready_since) / 1000);
    else s->seconds = e->stats_buf[next ^ 1u].seconds; /* the last connection's */
    s->tx_seconds = (int)(e->tx_total_frames / 50);
    uint64_t cpu = cpu_us();
    if (now >= e->wall_mark_ms + LOAD_WINDOW_MS) { /* microseconds per ms: permille */
        e->load_permille = (int)((cpu - e->cpu_mark_us) / (now - e->wall_mark_ms));
        if (e->load_permille > e->busiest_permille) e->busiest_permille = e->load_permille;
        e->cpu_mark_us = cpu;
        e->wall_mark_ms = now;
    }
    s->load_permille = e->load_permille;
    s->peak_us = e->peak_us;
    atomic_store(&e->stats_active, next);
    e->stats_at = now;
}

static void request_dial(mv_engine_t *e, const char *node, int refused_last);

/* The call is over: record why, then go idle, or try the next codec. */
static void call_ended(mv_engine_t *e) {
    if (e->iax.codec_refused && atomic_load(&e->running)) {
        elog(e, "node %s refused %s", e->status.node,
             mv_codec_info((mv_codec_id_t)e->codec)->label);
        int last = e->codec;
        e->refused |= 1u << last;
        e->total_up += e->iax.tx_bytes + (uint64_t)e->iax.tx_packets * IP_UDP_HEADERS;
        e->total_down += e->iax.rx_bytes + (uint64_t)e->iax.rx_packets * IP_UDP_HEADERS;
        close_call(e);
        e->iax.state = MV_IAX_IDLE;
        set_link(e, MV_LINK_PREPARING, "");
        request_dial(e, e->status.node, last);
        return;
    }
    elog(e, "call ended: %s (failed %d; packets sent %lu, received %lu, resent %lu; "
            "audio frames sent %lu, received %lu; late %u, concealed %u, skipped %u)",
         e->iax.reason, e->iax.failed, e->iax.tx_packets, e->iax.rx_packets,
         e->iax.retransmits, e->tx_frames, e->rx_frames, e->jitter.late, e->jitter.concealed,
         e->jitter.skipped);
    uint64_t connected_ms = e->ready_since ? now_ms() - e->ready_since : 0;
    if (connected_ms) {
        int average = (int)((cpu_us() - e->call_cpu_us) / connected_ms);
        elog(e, "engine load: average %d.%d%%, busiest 2 s %d.%d%% of one core; "
                "longest pass %d.%d ms",
             average / 10, average % 10, e->busiest_permille / 10, e->busiest_permille % 10,
             e->peak_us / 1000, e->peak_us / 100 % 10);
    }
    e->status.failed = e->iax.failed;
    close_call(e);
    set_link(e, MV_LINK_IDLE, e->iax.reason);
    e->total_up += e->iax.tx_bytes + (uint64_t)e->iax.tx_packets * IP_UDP_HEADERS;
    e->total_down += e->iax.rx_bytes + (uint64_t)e->iax.rx_packets * IP_UDP_HEADERS;
    uint64_t now = now_ms();
    e->iax.state = MV_IAX_IDLE;
    publish_stats(e, now); /* the call's last figures stay readable */
    e->ready_since = 0;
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

static void request_dial(mv_engine_t *e, const char *node, int refused_last) {
    atomic_store(&e->cancel, true); /* abandon any login in progress */
    pthread_mutex_lock(&e->job_lock);
    e->gen = ++e->job_gen;
    snprintf(e->job_node, sizeof(e->job_node), "%s", node);
    e->job_codecs = atomic_load(&e->codecs);
    e->job_refused = e->refused;
    e->job_refused_last = refused_last;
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
    e->refused = 0;
    request_dial(e, text, -1);
}

static void fail_dial(mv_engine_t *e, const char *why) {
    e->status.failed = 1;
    set_link(e, MV_LINK_IDLE, why);
}

static void place_call(mv_engine_t *e, mv_dial_info_t *info, uint16_t source_call,
                       int codec) {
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
    const mv_codec_info_t *ci = mv_codec_info((mv_codec_id_t)codec);
    e->codec = codec;
    e->status.codec = codec;
    mv_codec_reset(e->codecs_ready[codec]);
    mv_jitter_init(&e->jitter);
    mv_chain_restart(e->rx_chain);
    e->peak_us = 0;
    mv_resampler_reset(e->rx_from16);
    mv_resampler_reset(e->rx_from8);
    mv_resampler_reset(e->rx_out);
    e->playing = 0;
    e->tx_frames = e->rx_frames = 0;
    e->audio_up = e->audio_down = e->tx_total_frames = 0;
    e->ready_since = 0;
    e->who_until = e->who_last = 0;
    e->answers = 0;
    mv_board_write(&e->who, "");
    snprintf(e->callsign, sizeof(e->callsign), "%s", info->callsign);
    double limit = 32768.0 * pow(10.0, (LIMIT_DBFS - ci->headroom_db) / 20.0);
    e->ceiling = codec == MV_CODEC_ULAW ? mv_ulaw_level_at_or_below(limit) : (float)floor(limit);
    mv_limiter_init(&e->limiter, e->ceiling, ci->rate);
    elog(e, "calling %s offering %s", e->status.node, ci->label);
    mv_iax_dial_t d = {e->status.node, info->callsign, info->token, MV_IAX_USER, MV_IAX_SECRET,
                       source_call, ci->iax_format};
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
    int have = 0, ok = 0, codec = -1;
    uint16_t call = 0;
    if (pthread_mutex_trylock(&e->job_lock) != 0) return;
    if (e->result_ready && e->result_gen == e->gen) {
        have = 1;
        ok = e->result_ok;
        info = e->result;
        call = e->result_call;
        codec = e->result_codec;
        memcpy(err, e->result_error, sizeof(err));
        e->result_ready = 0;
        memset(&e->result, 0, sizeof(e->result));
    }
    pthread_mutex_unlock(&e->job_lock);
    if (!have) return;
    if (ok && codec >= 0) place_call(e, &info, call, codec);
    else fail_dial(e, err);
    volatile char *wipe = info.token; /* used once */
    for (size_t i = 0; i < sizeof(info.token); i++) wipe[i] = 0;
}

/* For sidetone and recording: exactly what goes to the encoder, brought up to
 * the Move's rate. */
static void monitor(mv_engine_t *e, const float *x, size_t n) {
    int rate = mv_codec_info((mv_codec_id_t)e->codec)->rate;
    float work[MV_BLOCK_MAX * 12 + 2], out[MV_BLOCK_MAX * 12 + 2];
    int16_t pcm[MV_BLOCK_MAX * 12 + 2];
    for (size_t at = 0; at < n; at += MV_BLOCK_MAX) {
        size_t c = n - at < MV_BLOCK_MAX ? n - at : MV_BLOCK_MAX, got = c;
        const float *at48 = x + at;
        if (rate != WORK_RATE) {
            got = mv_resampler_process(rate == 16000 ? e->side_from16 : e->side_from8, x + at, c,
                                       work);
            at48 = work;
        }
        size_t m = mv_resampler_process(e->side_out, at48, got, out);
        for (size_t i = 0; i < m; i++) {
            float v = out[i] > 32767.0f ? 32767.0f : out[i] < -32768.0f ? -32768.0f : out[i];
            pcm[i] = (int16_t)lrintf(v);
        }
        if (e->sidetone) mv_ring_write(&e->side, pcm, (uint32_t)m);
        mv_ring_write(&e->sent, pcm, (uint32_t)m);
    }
}

/* The mic chain's last stages: limit at the codec's rate, cut into frames,
 * encode and send. */
static void send_audio(mv_engine_t *e, float *x, size_t n, uint64_t now) {
    const mv_codec_info_t *ci = mv_codec_info((mv_codec_id_t)e->codec);
    mv_limiter_process(&e->limiter, x, x, n);
    for (size_t i = 0; i < n; i++) {
        float v = x[i];
        /* last guard: nothing above the ceiling reaches the encoder */
        if (v > e->ceiling) v = e->ceiling;
        if (v < -e->ceiling) v = -e->ceiling;
        x[i] = v;
        e->tx_pending[e->tx_fill++] = (int16_t)lrintf(v);
        if (e->tx_fill < ci->frame) continue;
        uint8_t payload[MV_CODEC_MAX_PAYLOAD];
        size_t len = mv_codec_encode(e->codecs_ready[e->codec], e->tx_pending, payload,
                                     sizeof(payload));
        if (len) {
            mv_iax_voice(&e->iax, payload, len, now);
            e->audio_up += len;
        }
        e->tx_total_frames++;
        e->tx_frames++;
        e->over_frames++;
        e->tx_fill = 0;
    }
    monitor(e, x, n);
}

static mv_resampler_t *decimator(mv_engine_t *e) {
    int rate = mv_codec_info((mv_codec_id_t)e->codec)->rate;
    return rate == 16000 ? e->tx_to16 : rate == 8000 ? e->tx_to8 : NULL;
}

/* `n` (at most MV_BLOCK_MAX * 2) samples at 48 kHz. */
static void push_work(mv_engine_t *e, float *x, size_t n, uint64_t now) {
    mv_resampler_t *d = decimator(e);
    if (!d) {
        send_audio(e, x, n, now);
        return;
    }
    float y[MV_BLOCK_MAX * 2 + 2];
    size_t got = mv_resampler_process(d, x, n, y);
    send_audio(e, y, got, now);
}

/* `n` (at most MV_BLOCK_MAX) mic samples at 44.1 kHz. */
static void push_mic(mv_engine_t *e, const float *x, size_t n, uint64_t now) {
    float work[MV_BLOCK_MAX * 2];
    size_t got = mv_resampler_process(e->tx_in, x, n, work);
    if (!e->over_replay) mv_chain_process(e->tx_chain, work, got);
    push_work(e, work, got, now);
}

static void finish_over(mv_engine_t *e, uint64_t now, int why) {
    float zero[MV_BLOCK_MAX] = {0};
    /* push the filter and limiter tails through, then fill the last frame */
    for (size_t tail = mv_resampler_tail(e->tx_in); tail;) {
        size_t c = tail < MV_BLOCK_MAX ? tail : MV_BLOCK_MAX;
        push_mic(e, zero, c, now);
        tail -= c;
    }
    for (size_t lag = e->over_replay ? 0 : mv_chain_latency(e->tx_chain); lag;) {
        float z[MV_BLOCK_MAX] = {0};
        size_t c = lag < MV_BLOCK_MAX ? lag : MV_BLOCK_MAX;
        mv_chain_process(e->tx_chain, z, c);
        push_work(e, z, c, now);
        lag -= c;
    }
    mv_resampler_t *d = decimator(e);
    for (size_t tail = d ? mv_resampler_tail(d) : 0; tail;) {
        float z[MV_BLOCK_MAX] = {0};
        size_t c = tail < MV_BLOCK_MAX ? tail : MV_BLOCK_MAX;
        push_work(e, z, c, now);
        tail -= c;
    }
    float z[MV_BLOCK_MAX] = {0};
    send_audio(e, z, (size_t)e->limiter.lookahead, now);
    while (e->tx_fill) {
        float last[1] = {0};
        send_audio(e, last, 1, now);
    }
    mv_iax_unkey(&e->iax, now);
    e->in_over = 0;
    static const char *const WHY[] = {"", ", link lost", ", moved to background",
                                      ", interface stalled", ", time limit"};
    elog(e, "transmit ended after %.1f s%s", e->over_frames * 0.02,
         why >= 0 && why < 5 ? WHY[why] : "");
}

static void transmit(mv_engine_t *e, uint64_t now) {
    mic_block_t b;
    while (mv_ring_read(&e->mic, &b, 1)) {
        if (!mv_iax_ready(&e->iax, now)) {
            e->in_over = 0;
            continue;
        }
        if (b.end) {
            if (e->in_over) finish_over(e, now, b.why);
            continue;
        }
        if (!e->in_over) {
            e->in_over = 1;
            e->over_replay = b.replay;
            e->tx_fill = 0;
            e->over_frames = 0;
            mv_resampler_reset(e->tx_in);
            mv_resampler_reset(e->tx_to16);
            mv_resampler_reset(e->tx_to8);
            mv_resampler_reset(e->side_from8);
            mv_resampler_reset(e->side_from16);
            mv_resampler_reset(e->side_out);
            mv_chain_restart(e->tx_chain);
            mv_limiter_reset(&e->limiter);
            elog(e, b.replay ? "transmit started, replay" : "transmit started");
            mv_iax_key(&e->iax, now);
        }
        float in[MV_BLOCK_MAX];
        for (int i = 0; i < b.n; i++) in[i] = b.s[i];
        push_mic(e, in, b.n, now);
    }
}

/* `n` (at most CHUNK) received samples at the codec's rate, to the speaker. */
static void speak_chunk(mv_engine_t *e, const float *x, size_t n) {
    int rate = mv_codec_info((mv_codec_id_t)e->codec)->rate;
    float work[CHUNK * 6 + 2];
    size_t got = n;
    if (rate != WORK_RATE) {
        mv_resampler_t *up = rate == 16000 ? e->rx_from16 : e->rx_from8;
        got = mv_resampler_process(up, x, n, work);
    } else {
        memcpy(work, x, n * sizeof(float));
    }
    mv_chain_process(e->rx_chain, work, got);
    float out[CHUNK * 6 + 2];
    size_t m = mv_resampler_process(e->rx_out, work, got, out);
    int16_t pcm[CHUNK * 6 + 2];
    for (size_t i = 0; i < m; i++) {
        float v = out[i] > 32767.0f ? 32767.0f : out[i] < -32768.0f ? -32768.0f : out[i];
        pcm[i] = (int16_t)lrintf(v);
    }
    mv_ring_write(&e->speaker, pcm, (uint32_t)m);
}

static void speak(mv_engine_t *e, const int16_t *pcm, size_t n) {
    for (size_t at = 0; at < n; at += CHUNK) {
        float x[CHUNK];
        size_t c = n - at < CHUNK ? n - at : CHUNK;
        for (size_t i = 0; i < c; i++) x[i] = pcm[at + i];
        speak_chunk(e, x, c);
    }
}

/* Keep a short run of received audio ready; the audio callback consuming it is
 * what clocks playout. */
static void play(mv_engine_t *e, uint64_t now) {
    uint8_t packet[MV_CODEC_MAX_PAYLOAD];
    int16_t pcm[DECODE_MAX];
    while (mv_ring_count(&e->speaker) < SPEAKER_TARGET) {
        size_t len;
        mv_jitter_result_t r = mv_jitter_get(&e->jitter, packet, &len, now);
        if (r == MV_JB_NONE) {
            if (e->playing && e->jitter.state == MV_JB_IDLE) {
                /* let the end of the over out of the filters */
                int rate = mv_codec_info((mv_codec_id_t)e->codec)->rate;
                memset(pcm, 0, sizeof(int16_t) * 1024);
                for (int i = 0; i < FLUSH_PASSES; i++) speak(e, pcm, (size_t)rate / 50);
                e->playing = 0;
            }
            return;
        }
        mv_codec_t *codec = e->codecs_ready[e->codec];
        size_t n = r == MV_JB_AUDIO ? mv_codec_decode(codec, packet, len, pcm, DECODE_MAX)
                                    : mv_codec_conceal(codec, pcm, DECODE_MAX);
        if (!n) continue;
        speak(e, pcm, n);
        e->playing = 1;
    }
}

static void take_settings(mv_engine_t *e) {
    mv_proc_cfg_t cfg;
    while (mv_ring_read(&e->proc, &cfg, 1)) {
        mv_chain_configure(e->tx_chain, &cfg.tx);
        mv_chain_configure(e->rx_chain, &cfg.rx);
        e->sidetone = cfg.sidetone_on;
    }
}

static void finish_who(mv_engine_t *e, unsigned id, mv_who_t result) {
    e->status.who_id = id;
    e->status.who_result = (int)result;
    e->status_dirty = 1;
}

/* DTMF digits and talker queries from the user. */
static void requests(mv_engine_t *e, uint64_t now) {
    char digit;
    while (mv_ring_read(&e->dtmf, &digit, 1)) {
        if (!mv_iax_ready(&e->iax, now)) continue;
        char text[64];
        snprintf(text, sizeof(text), "D %s %s %u %c", e->status.node, e->callsign,
                 ++e->dtmf_seq, digit);
        if (mv_iax_text(&e->iax, text, now)) elog(e, "DTMF digit sent");
    }
    unsigned id = atomic_load(&e->who_wanted);
    if (id != e->who_id) {
        e->who_id = id; /* a query still waiting now answers to this id */
        if (!mv_iax_ready(&e->iax, now)) {
            e->who_until = 0;
            finish_who(e, id, MV_WHO_NOT_CONNECTED);
        } else if (e->who_last && now - e->who_last < MV_WHO_SPACING_MS) {
            if (!e->who_until) finish_who(e, id, MV_WHO_TOO_SOON);
        } else {
            char text[64];
            snprintf(text, sizeof(text), "K? * %s 0 0", e->callsign);
            e->answers = 0;
            if (mv_iax_text(&e->iax, text, now)) {
                e->who_last = now;
                e->who_until = now + MV_WHO_WAIT_MS;
                elog(e, "asked linked nodes who is transmitting");
            } else {
                finish_who(e, id, MV_WHO_TOO_SOON);
            }
        }
    }
    if (e->who_until && (now >= e->who_until || !mv_iax_ready(&e->iax, now))) {
        char text[MV_WHO_TEXT_MAX];
        size_t at = 0;
        text[0] = '\0';
        for (int i = 0; i < e->answers && at + 32 < sizeof(text); i++)
            at += (size_t)snprintf(text + at, sizeof(text) - at, "%s%s,%d,%lu", i ? ";" : "",
                                   e->answer[i].node, e->answer[i].keyed,
                                   e->answer[i].seconds);
        mv_board_write(&e->who, text);
        e->who_until = 0;
        finish_who(e, e->who_id, MV_WHO_DONE);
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

        uint64_t busy_from = cpu_us();
        take_settings(e);
        uint64_t c = atomic_load(&e->command);
        if (c != command) {
            command = c;
            handle_command(e, (uint32_t)c);
        }
        take_result(e);

        uint64_t now = now_ms();
        if (call_active(e)) {
            ssize_t n;
            /* bounded, so a flood cannot starve the audio */
            for (int k = 0; k < 64 && (n = recv(e->sock, e->datagram, sizeof(e->datagram), 0)) > 0;
                 k++)
                mv_iax_input(&e->iax, e->datagram, (size_t)n, now);
            mv_iax_tick(&e->iax, now);
        }
        if (e->iax.state == MV_IAX_ENDED) {
            call_ended(e);
        } else if (call_active(e)) {
            if (e->iax.state == MV_IAX_ACCEPTED) set_link(e, MV_LINK_ACCEPTED, "");
            if (e->iax.state == MV_IAX_UP) set_link(e, MV_LINK_UP, "");
        }

        int ready = mv_iax_ready(&e->iax, now);
        /* for the recorder, a connection starts at the answer, as its audio does */
        uint64_t to = 0;
        if (e->iax.state == MV_IAX_UP)
            to = (uint64_t)mv_codec_info((mv_codec_id_t)e->codec)->rate << 32 |
                 (uint32_t)strtoul(e->status.node, NULL, 10);
        atomic_store(&e->connected, to);
        if (ready != e->status.ready) {
            e->status.ready = ready;
            e->status_dirty = 1;
            if (ready) {
                e->ready_since = e->wall_mark_ms = now;
                e->call_cpu_us = e->cpu_mark_us = cpu_us();
                e->load_permille = e->busiest_permille = 0;
                elog(e, "connected to %s using %s", e->status.node,
                     mv_codec_info((mv_codec_id_t)e->codec)->label);
                if (pthread_mutex_trylock(&e->job_lock) == 0) {
                    memcpy(e->accepted_node, e->status.node, sizeof(e->accepted_node));
                    e->accepted_codec = e->codec;
                    pthread_mutex_unlock(&e->job_lock);
                }
            }
        }
        transmit(e, now);
        requests(e, now);
        if (ready && now - e->stats_at >= STATS_MS) publish_stats(e, now);
        unsigned version = mv_board_version(&e->links);
        if (version != e->status.links_version) {
            e->status.links_version = version;
            e->status_dirty = 1;
        }
        version = mv_board_version(&e->message);
        if (version != e->status.message_version) {
            e->status.message_version = version;
            e->status_dirty = 1;
        }
        if (e->status.rx && now - e->last_voice_ms > RX_SILENCE_MS) end_remote_over(e);
        play(e, now);
        atomic_store(&e->rx_active, e->playing || e->status.rx);
        if (e->status.buffer_ms != e->jitter.target_ms) {
            e->status.buffer_ms = e->jitter.target_ms;
            e->status_dirty = 1;
        }

        if (e->status_dirty || e->status.tx_frames != e->tx_frames) {
            e->status_dirty = 0;
            publish(e);
        }
        atomic_store(&e->ready, ready);
        int busy = (int)(cpu_us() - busy_from);
        if (ready && busy > e->peak_us) e->peak_us = busy;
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
    mv_ring_init(&e->dtmf, e->dtmf_store, sizeof(char), DTMF_QUEUE);
    mv_ring_init(&e->proc, e->proc_store, sizeof(mv_proc_cfg_t), PROC_QUEUE);
    mv_ring_init(&e->side, e->side_store, sizeof(int16_t), SIDE_SAMPLES);
    mv_ring_init(&e->sent, e->sent_store, sizeof(int16_t), SIDE_SAMPLES);
    mv_board_init(&e->links, e->links_text, sizeof(e->links_text));
    mv_board_init(&e->message, e->message_text, sizeof(e->message_text));
    mv_board_init(&e->who, e->who_text, sizeof(e->who_text));
    e->stats_buf[0].rtt_ms = e->stats_buf[1].rtt_ms = -1;
    mv_iax_callbacks_t cb = {e, on_send, on_voice, on_remote_key, on_text};
    mv_iax_init(&e->iax, &cb);
    mv_jitter_init(&e->jitter);
    mv_codec_list_t all = mv_codec_list_default();
    atomic_store(&e->codecs, mv_codec_list_pack(&all));
    e->codec = MV_CODEC_ULAW;
    e->status.codec = -1;
    publish(e);
    /* everything the realtime thread will need is allocated here */
    e->tx_in = mv_resampler_create(MOVE_RATE, WORK_RATE, FULL_PASS, FULL_STOP);
    e->tx_to16 = mv_resampler_create(WORK_RATE, 16000, WIDE_PASS, WIDE_STOP);
    e->tx_to8 = mv_resampler_create(WORK_RATE, 8000, NARROW_PASS, NARROW_STOP);
    e->rx_from16 = mv_resampler_create(16000, WORK_RATE, WIDE_PASS, WIDE_STOP);
    e->rx_from8 = mv_resampler_create(8000, WORK_RATE, NARROW_PASS, NARROW_STOP);
    e->rx_out = mv_resampler_create(WORK_RATE, MOVE_RATE, FULL_PASS, FULL_STOP);
    e->side_from16 = mv_resampler_create(16000, WORK_RATE, WIDE_PASS, WIDE_STOP);
    e->side_from8 = mv_resampler_create(8000, WORK_RATE, NARROW_PASS, NARROW_STOP);
    e->side_out = mv_resampler_create(WORK_RATE, MOVE_RATE, FULL_PASS, FULL_STOP);
    e->tx_chain = mv_chain_create();
    e->rx_chain = mv_chain_create();
    int have = e->tx_in && e->tx_to16 && e->tx_to8 && e->rx_from16 && e->rx_from8 && e->rx_out &&
               e->side_from16 && e->side_from8 && e->side_out && e->tx_chain && e->rx_chain;
    for (int i = 0; i < MV_CODEC_COUNT; i++) {
        e->codecs_ready[i] = mv_codec_create((mv_codec_id_t)i);
        have = have && e->codecs_ready[i];
    }

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
#ifdef __linux__
    pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
#endif
    pthread_mutex_init(&e->job_lock, &attr);
    pthread_mutexattr_destroy(&attr);

    atomic_store(&e->running, true);
    if (have) {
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
    mv_resampler_destroy(e->tx_in);
    mv_resampler_destroy(e->tx_to16);
    mv_resampler_destroy(e->tx_to8);
    mv_resampler_destroy(e->rx_from16);
    mv_resampler_destroy(e->rx_from8);
    mv_resampler_destroy(e->rx_out);
    mv_resampler_destroy(e->side_from16);
    mv_resampler_destroy(e->side_from8);
    mv_resampler_destroy(e->side_out);
    mv_chain_destroy(e->tx_chain);
    mv_chain_destroy(e->rx_chain);
    for (int i = 0; i < MV_CODEC_COUNT; i++) mv_codec_destroy(e->codecs_ready[i]);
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

void mv_engine_set_codecs(mv_engine_t *e, uint32_t packed) {
    if (mv_codec_list_unpack(packed).count) atomic_store(&e->codecs, packed);
}

void mv_engine_mic(mv_engine_t *e, const int16_t *mono, int frames, int replay) {
    mic_block_t b;
    if (frames > MV_BLOCK_MAX) frames = MV_BLOCK_MAX;
    memcpy(b.s, mono, (size_t)frames * sizeof(int16_t));
    b.n = (uint16_t)frames;
    b.end = 0;
    b.why = 0;
    b.replay = replay != 0;
    /* keep one slot free so the end mark can always be queued */
    if (mv_ring_count(&e->mic) < MIC_BLOCKS - 1) mv_ring_write(&e->mic, &b, 1);
}

void mv_engine_mic_end(mv_engine_t *e, int why) {
    mic_block_t b = {{0}, 0, 1, (uint16_t)why, 0};
    mv_ring_write(&e->mic, &b, 1);
}

int mv_engine_set_proc(mv_engine_t *e, const mv_proc_cfg_t *cfg) {
    return (int)mv_ring_write(&e->proc, cfg, 1);
}

/* Whole blocks from a ring the engine fills in bursts, once a little has
 * gathered. Returns 0 while there is not enough. */
static int steady(mv_ring_t *ring, int *playing, int16_t *mono, int frames) {
    if (mv_ring_count(ring) < (uint32_t)(*playing ? frames : SIDE_PREBUFFER)) {
        *playing = 0; /* ran dry: gather a little again */
        return 0;
    }
    *playing = 1;
    return (int)mv_ring_read(ring, mono, (uint32_t)frames);
}

int mv_engine_sidetone(mv_engine_t *e, int16_t *mono, int frames, int listen) {
    if (!listen) {
        int16_t drop[MV_BLOCK_MAX];
        while (mv_ring_read(&e->side, drop, MV_BLOCK_MAX)) {
        }
        e->side_playing = 0;
        return 0;
    }
    return steady(&e->side, &e->side_playing, mono, frames);
}

int mv_engine_sent(mv_engine_t *e, int16_t *mono, int frames, int live) {
    if (live) return steady(&e->sent, &e->sent_playing, mono, frames);
    e->sent_playing = 0; /* the end of an over: take whatever is left */
    return (int)mv_ring_read(&e->sent, mono, (uint32_t)frames);
}

uint32_t mv_engine_node(const mv_engine_t *e, uint32_t *rate) {
    uint64_t v = atomic_load(&((mv_engine_t *)e)->connected);
    *rate = (uint32_t)(v >> 32);
    return (uint32_t)v;
}

void mv_engine_dtmf(mv_engine_t *e, char digit) {
    if (digit && strchr("0123456789*#ABCD", digit)) mv_ring_write(&e->dtmf, &digit, 1);
}

void mv_engine_who(mv_engine_t *e, unsigned id) {
    if (id) atomic_store(&e->who_wanted, id);
}

int mv_engine_message(mv_engine_t *e, char *out, size_t cap) {
    unsigned version;
    return mv_board_read(&e->message, out, cap, &version);
}

int mv_engine_links(mv_engine_t *e, char *out, size_t cap, unsigned *version) {
    return mv_board_read(&e->links, out, cap, version);
}

int mv_engine_who_answers(mv_engine_t *e, char *out, size_t cap) {
    unsigned version;
    return mv_board_read(&e->who, out, cap, &version);
}

void mv_engine_stats(mv_engine_t *e, mv_stats_t *out) {
    *out = e->stats_buf[atomic_load(&e->stats_active)];
}

void mv_engine_speaker(mv_engine_t *e, int16_t *mono, int frames) {
    uint32_t got = mv_ring_read(&e->speaker, mono, (uint32_t)frames);
    memset(mono + got, 0, ((size_t)frames - got) * sizeof(int16_t));
}

int mv_engine_ready(const mv_engine_t *e) { return atomic_load(&((mv_engine_t *)e)->ready); }

int mv_engine_rx_active(const mv_engine_t *e) {
    return atomic_load(&((mv_engine_t *)e)->rx_active);
}

void mv_engine_status(mv_engine_t *e, mv_status_t *out) {
    *out = e->status_buf[atomic_load(&e->status_active)];
}
