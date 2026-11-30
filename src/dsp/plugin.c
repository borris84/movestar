/* Movestar: Schwung plugin entry points.
 *
 * render_block, set_param and get_param run on the audio callback: no I/O, no
 * allocation, no locks, no logging. All threads belong to the engine and are
 * made and joined in create_instance and destroy_instance. */
#include "engine.h"
#include "json.h"
#include "levels.h"
#include "plugin_api_v1.h"
#include "ptt.h"
#include "recorder.h"
#include "store.h"

#include <fcntl.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The UI repeats its report about every 200 ms. Silence this long means it has
 * stalled or died, and a held or latched key must not stay on the air. */
#define UI_STALL_FRAMES (MV_PTT_RATE * 3 / 2)
/* the longest transmission that can be set, and the default: app_rpt's totime */
#define TX_LIMIT_SECONDS ((int)(MV_PTT_TIMEOUT_FRAMES / MV_PTT_RATE))

#define SESSION_LEN 32 /* hex digits */
/* The key numbers a replay on the air uses. The UI's stay below this bit. */
#define AIR_KEY 0x80000000u

/* End-of-over sound styles, in the order the UI offers them. */
enum { END_BEEP = 0, END_CHIRP, END_OFF, END_STYLES };

typedef struct {
    mv_engine_t *engine;
    mv_store_t *store;
    mv_recorder_t *recorder;
    char session[SESSION_LEN + 1]; /* this launch's code, fixed at creation */
    atomic_uint refused;           /* writes that did not carry it */

    /* for the web page, private to get_param */
    uint32_t web_signature;
    unsigned web_rev;
    char web_links[MV_LINKS_MAX];

    /* from set_param */
    atomic_int parked;
    atomic_uint key_id, host_state_age;
    atomic_int key_style, key_db, end_style, end_db;
    atomic_uint config_rev;
    atomic_int air_wanted; /* the replay playing is to be transmitted */
    atomic_int muted;
    atomic_int speaker; /* the built-in speaker is in use */
    atomic_int volume_db, duck_db;
    atomic_int tx_limit; /* seconds */
    atomic_int sidetone_on, duck_on_tx;
    _Atomic float sidetone_gain;
    atomic_uint proc_rev, rec_rev;
    atomic_int side_open;

    /* from render_block */
    atomic_int tx_state;
    atomic_uint tx_frames, release_seq, release_why;

    /* render_block private */
    int air_on;          /* a replay on the air has been taken up */
    uint32_t air_id;     /* its key number */
    uint32_t air_lead;   /* frames of its leading silence still to pass */
    mv_ptt_t ptt;
    mv_cue_t end_cue;
    int rx_was_active;
    uint32_t releases_seen;
    float rx_gain;
    uint32_t headphones_run;
} movestar_t;

static const host_api_v1_t *g_host = NULL;

/* Never call from the audio callback. */
static void mv_log(const char *msg) {
    char buf[256];
    snprintf(buf, sizeof(buf), "movestar: %s", msg);
    if (g_host && g_host->log) g_host->log(buf);
    else fprintf(stderr, "%s\n", buf);
}

/* Recordings go where Move's sample browser finds them: beside the Schwung
 * folder this module is in. Anywhere else (tests), beside the module. */
static void recordings_dir(const char *module_dir, char *out, size_t cap) {
    const char *at = strstr(module_dir, "/schwung/modules/");
    if (at)
        snprintf(out, cap, "%.*s/UserLibrary/Samples/Movestar", (int)(at - module_dir),
                 module_dir);
    else
        snprintf(out, cap, "%s/recordings", module_dir);
}

static int new_session(char out[SESSION_LEN + 1]) {
    unsigned char raw[SESSION_LEN / 2];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, raw, sizeof(raw));
    close(fd);
    if (n != (ssize_t)sizeof(raw)) return 0;
    for (size_t i = 0; i < sizeof(raw); i++) snprintf(out + 2 * i, 3, "%02x", raw[i]);
    return 1;
}

static void *create_instance(const char *module_dir, const char *json_defaults) {
    (void)json_defaults;
    movestar_t *m = calloc(1, sizeof(*m));
    if (!m) return NULL;
    mv_ptt_init(&m->ptt);
    m->rx_gain = 1.0f;
    atomic_store(&m->speaker, 1); /* assume the speaker until told otherwise */
    atomic_store(&m->duck_db, 12);
    atomic_store(&m->duck_on_tx, 1);
    atomic_store(&m->key_db, -20);
    atomic_store(&m->end_db, -20);
    atomic_store(&m->tx_limit, TX_LIMIT_SECONDS);
    atomic_store(&m->host_state_age, UI_STALL_FRAMES + 1);
    const char *dir = module_dir ? module_dir : ".";
    m->engine = new_session(m->session) ? mv_engine_create(dir, mv_log) : NULL;
    m->store = m->engine ? mv_store_create(dir, NULL, mv_log) : NULL;
    char samples[512];
    recordings_dir(dir, samples, sizeof(samples));
    m->recorder = m->store ? mv_recorder_create(samples, dir, NULL, mv_log) : NULL;
    if (!m->recorder) {
        mv_log("could not start the engine");
        mv_store_destroy(m->store);
        mv_engine_destroy(m->engine);
        free(m);
        return NULL;
    }
    mv_log("instance created");
    return m;
}

static void destroy_instance(void *instance) {
    movestar_t *m = instance;
    if (!m) return;
    mv_engine_destroy(m->engine);
    mv_store_destroy(m->store);
    mv_recorder_destroy(m->recorder); /* finishes any recording */
    mv_log("instance destroyed");
    free(m);
}

static void on_midi(void *instance, const uint8_t *msg, int len, int source) {
    (void)instance;
    (void)msg;
    (void)len;
    (void)source;
}

static int within(int v, int low, int high, int fallback) {
    return v >= low && v <= high ? v : fallback;
}

/* "revision|background cut dB,volume dB|key style,key dB,end style,end dB|codec,...
 * |longest transmission, seconds" */
static void configure(movestar_t *m, const char *val) {
    unsigned rev;
    int duck, volume, ks, kdb, es, edb, limit = TX_LIMIT_SECONDS;
    char codecs[64];
    if (sscanf(val, "%u|%d,%d|%d,%d,%d,%d|%63[^|]|%d", &rev, &duck, &volume, &ks, &kdb, &es,
               &edb, codecs, &limit) < 8)
        return;
    mv_codec_list_t list = mv_codec_list_parse(codecs);
    if (!list.count) return;
    mv_engine_set_codecs(m->engine, mv_codec_list_pack(&list));
    atomic_store(&m->duck_db, within(duck, 0, 40, 12));
    atomic_store(&m->volume_db, within(volume, -40, 12, 0));
    atomic_store(&m->key_style, within(ks, 0, MV_KEY_STYLES - 1, 0));
    atomic_store(&m->key_db, within(kdb, -40, -6, -20));
    atomic_store(&m->end_style, within(es, 0, END_STYLES - 1, 0));
    atomic_store(&m->end_db, within(edb, -40, -6, -20));
    atomic_store(&m->tx_limit, within(limit, 10, TX_LIMIT_SECONDS, TX_LIMIT_SECONDS));
    atomic_store(&m->config_rev, rev);
}

/* "revision|tx|rx|sidetone,dB|duck": see mv_proc_parse. Acknowledged only once
 * the engine can take it; the UI resends until then. */
static void process_settings(movestar_t *m, const char *val) {
    char *end;
    unsigned long rev = strtoul(val, &end, 10);
    mv_proc_cfg_t cfg;
    mv_proc_defaults(&cfg);
    if (!rev || *end != '|' || !mv_proc_parse(end + 1, &cfg)) return;
    if (!mv_engine_set_proc(m->engine, &cfg)) return;
    atomic_store(&m->sidetone_on, cfg.sidetone_on);
    atomic_store(&m->sidetone_gain, powf(10.0f, cfg.sidetone_db / 20.0f));
    atomic_store(&m->duck_on_tx, cfg.duck_on_tx);
    atomic_store(&m->proc_rev, (unsigned)rev);
}

/* "revision|mode,pause ms,outgoing,buffer minutes,longest file minutes,
 * 44.1 kHz,time log". Acknowledged only once the recorder can take it. */
static void record_settings(movestar_t *m, const char *val) {
    unsigned rev;
    mv_rec_cfg_t c;
    mv_rec_defaults(&c);
    int mode, pause, outgoing, buffer, file, full, log;
    if (sscanf(val, "%u|%d,%d,%d,%d,%d,%d,%d", &rev, &mode, &pause, &outgoing, &buffer, &file,
               &full, &log) != 8 || !rev)
        return;
    c.mode = within(mode, 0, MV_REC_MODES - 1, c.mode);
    c.pause_ms = within(pause, 0, 2000, c.pause_ms);
    c.outgoing = outgoing != 0;
    c.capture_min = within(buffer, 0, 15, c.capture_min);
    c.file_min = within(file, 1, 60, c.file_min);
    c.full_rate = full != 0;
    c.time_log = log != 0;
    if (mv_recorder_configure(m->recorder, &c)) atomic_store(&m->rec_rev, rev);
}

/* "id|argument": a download or a file write for the UI. */
static void store_request(movestar_t *m, mv_store_kind_t kind, const char *val) {
    char *end;
    unsigned long id = strtoul(val, &end, 10);
    if (id && *end == '|') mv_store_request(m->store, kind, (unsigned)id, end + 1);
}

/* What follows the session code and its space, or NULL. Every write must start
 * with the code, which the on-device screen reads with get_param("session"):
 * parameter writes can reach a tool from elsewhere, and these ones can connect,
 * transmit and record. */
static const char *admitted(const movestar_t *m, const char *val) {
    if (strnlen(val, SESSION_LEN + 1) <= SESSION_LEN) return NULL;
    unsigned differ = (unsigned)(val[SESSION_LEN] ^ ' ');
    for (int i = 0; i < SESSION_LEN; i++) differ |= (unsigned)(val[i] ^ m->session[i]);
    return differ ? NULL : val + SESSION_LEN + 1;
}

/* Names "load", "unload" and "__ready" belong to Schwung; never use them. */
static void set_param(void *instance, const char *key, const char *val) {
    movestar_t *m = instance;
    if (!m || !key || !val) return;
    val = admitted(m, val);
    if (!val) {
        atomic_fetch_add(&m->refused, 1);
        return;
    }

    if (strcmp(key, "host_state") == 0) { /* "parked,key_id,speaker" */
        if ((val[0] == '0' || val[0] == '1') && val[1] == ',') {
            char *end;
            unsigned long id = strtoul(val + 2, &end, 10);
            atomic_store(&m->parked, val[0] == '1');
            atomic_store(&m->key_id, (unsigned)id & ~AIR_KEY);
            /* anything but a clear "no" counts as the speaker */
            atomic_store(&m->speaker, !(end[0] == ',' && end[1] == '0'));
            atomic_store(&m->host_state_age, 0);
        }
    } else if (strcmp(key, "connect") == 0) {
        mv_engine_connect(m->engine, val);
    } else if (strcmp(key, "disconnect") == 0) {
        atomic_store(&m->key_id, 0);
        mv_engine_disconnect(m->engine);
    } else if (strcmp(key, "config") == 0) {
        configure(m, val);
    } else if (strcmp(key, "proc") == 0) {
        process_settings(m, val);
    } else if (strcmp(key, "mute") == 0) {
        atomic_store(&m->muted, val[0] == '1');
    } else if (strcmp(key, "dtmf") == 0) {
        for (const char *p = val; *p && p < val + 32; p++) mv_engine_dtmf(m->engine, *p);
    } else if (strcmp(key, "who") == 0) {
        mv_engine_who(m->engine, (unsigned)strtoul(val, NULL, 10));
    } else if (strcmp(key, "rec_config") == 0) {
        record_settings(m, val);
    } else if (strcmp(key, "record") == 0) {
        mv_recorder_record(m->recorder, val[0] == '1');
    } else if (strcmp(key, "capture") == 0) {
        mv_recorder_capture(m->recorder);
    } else if (strcmp(key, "replay") == 0) { /* "1" local, "2" on the air, "0" stop */
        if (val[0] != '1' && val[0] != '2') {
            atomic_store(&m->air_wanted, 0);
            mv_recorder_replay_stop(m->recorder);
        } else if (!mv_recorder_replaying(m->recorder)) {
            atomic_store(&m->air_wanted, val[0] == '2');
            mv_recorder_replay(m->recorder);
        }
    } else if (strcmp(key, "dir_update") == 0) {
        store_request(m, MV_STORE_DIRECTORY, val);
    } else if (strcmp(key, "dir_stats") == 0) {
        store_request(m, MV_STORE_STATS, val);
    } else if (strcmp(key, "save_config") == 0) {
        store_request(m, MV_STORE_CONFIG, val);
    } else if (strcmp(key, "save_password") == 0) {
        store_request(m, MV_STORE_PASSWORD, val);
    }
}

/* What the web page shows of the connection. Anyone who can reach the Move may
 * read it, so nothing private goes in. */
typedef struct {
    mv_status_t s;
    int tx, muted, parked, recording;
    unsigned refused;
} web_t;

static uint32_t mix(uint32_t hash, uint32_t v) { return (hash ^ v) * 16777619u; }

/* Reads the values, and counts up web_rev whenever one of them has changed. */
static void web_values(movestar_t *m, web_t *w) {
    mv_rec_status_t rec;
    mv_engine_status(m->engine, &w->s);
    mv_recorder_status(m->recorder, &rec);
    w->tx = atomic_load(&m->tx_state) == (int)MV_PTT_TX;
    w->muted = atomic_load(&m->muted);
    w->parked = atomic_load(&m->parked);
    w->recording = rec.recording;
    w->refused = atomic_load(&m->refused);
    const uint32_t all[] = {(uint32_t)w->s.link, (uint32_t)w->s.ready, (uint32_t)w->s.rx,
                            (uint32_t)w->s.failed, (uint32_t)w->s.codec, w->s.event,
                            w->s.links_version, (uint32_t)w->tx, (uint32_t)w->muted,
                            (uint32_t)w->parked, (uint32_t)w->recording, w->refused};
    uint32_t signature = 2166136261u;
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) signature = mix(signature, all[i]);
    if (signature != m->web_signature || !m->web_rev) {
        m->web_signature = signature;
        m->web_rev++;
    }
}

/* One flat JSON object, as Schwung Manager expects of "state". */
static int web_state(movestar_t *m, char *buf, int buf_len) {
    web_t w;
    web_values(m, &w);
    mv_stats_t stats;
    mv_engine_stats(m->engine, &stats);
    const mv_codec_info_t *codec =
        w.s.codec >= 0 ? mv_codec_info((mv_codec_id_t)w.s.codec) : NULL;
    char node[40], message[200];
    if (mv_json_escape(w.s.node, node, sizeof(node)) < 0) node[0] = '\0';
    if (mv_json_escape(w.s.message, message, sizeof(message)) < 0) message[0] = '\0';
    int n = snprintf(buf, (size_t)buf_len,
                     "{\"rui_rev\":%u,\"link\":%d,\"ready\":%d,\"failed\":%d,\"node\":\"%s\","
                     "\"msg\":\"%s\",\"codec\":\"%s\",\"seconds\":%d,\"rx\":%d,\"tx\":%d,"
                     "\"muted\":%d,\"parked\":%d,\"recording\":%d,\"refused\":%u,\"links\":\"",
                     m->web_rev, (int)w.s.link, w.s.ready, w.s.failed, node, message,
                     codec ? codec->key : "", w.s.link == MV_LINK_UP ? stats.seconds : 0,
                     w.s.rx, w.tx, w.muted, w.parked, w.recording, w.refused);
    if (n < 0 || n + 3 > buf_len) return -1;
    /* a list being rewritten at this instant is left empty and sent next time */
    unsigned version;
    if (mv_engine_links(m->engine, m->web_links, sizeof(m->web_links), &version) < 0) {
        m->web_links[0] = '\0';
        m->web_signature = 0;
    }
    int l = mv_json_escape(m->web_links, buf + n, (size_t)(buf_len - n - 2));
    if (l < 0) l = 0; /* too long for the buffer: no list */
    n += l;
    memcpy(buf + n, "\"}", 3);
    return n + 2;
}

static int get_param(void *instance, const char *key, char *buf, int buf_len) {
    movestar_t *m = instance;
    if (!m || !key || !buf || buf_len <= 0) return -1;
    int n = -1;
    if (strcmp(key, "module_id") == 0) {
        n = snprintf(buf, (size_t)buf_len, "movestar");
    } else if (strcmp(key, "session") == 0) {
        /* Only the on-device screen can ask for this by name. It must never
         * become part of "state" or of anything else a web page is given. */
        n = snprintf(buf, (size_t)buf_len, "%s", m->session);
    } else if (strcmp(key, "state") == 0) {
        n = web_state(m, buf, buf_len);
    } else if (strcmp(key, "rui_poll") == 0) { /* "revision:playing:tick:bpm" */
        web_t w;
        web_values(m, &w);
        n = snprintf(buf, (size_t)buf_len, "%u:0:0:0", m->web_rev);
    } else if (strcmp(key, "status") == 0) {
        mv_status_t s;
        mv_engine_status(m->engine, &s);
        /* ';' and '=' delimit the string */
        for (char *p = s.message; *p; p++)
            if (*p == ';' || *p == '=') *p = ' ';
        const mv_codec_info_t *codec =
            s.codec >= 0 ? mv_codec_info((mv_codec_id_t)s.codec) : NULL;
        /* the last finished request of each kind, and how it went */
        unsigned id[MV_STORE_KINDS];
        mv_store_result_t result[MV_STORE_KINDS];
        for (int k = 0; k < MV_STORE_KINDS; k++)
            mv_store_status(m->store, (mv_store_kind_t)k, &id[k], &result[k]);
        mv_rec_status_t rec;
        mv_recorder_status(m->recorder, &rec);
        n = snprintf(buf, (size_t)buf_len,
                     "link=%d;ready=%d;rx=%d;failed=%d;ev=%u;node=%s;msg=%s;codec=%s;buf=%d;"
                     "tx=%d;txs=%u;rel=%u;why=%u;parked=%d;cfg=%u;"
                     "dbs=%u;dbr=%d;sts=%u;str=%d;cfs=%u;cfr=%d;pws=%u;pwr=%d;"
                     "ls=%u;wq=%u;wr=%d;mu=%d;prc=%u;sg=%d;"
                     "rcv=%u;rec=%d;rs=%d;rf=%d;lp=%d;lo=%d;ch=%d;rv=%u;rr=%d;rd=%d;rn=%d;ms=%u",
                     (int)s.link, s.ready, s.rx, s.failed, s.event, s.node, s.message,
                     codec ? codec->key : "", s.buffer_ms,
                     atomic_load(&m->tx_state),
                     atomic_load(&m->tx_frames) / MV_PTT_RATE, atomic_load(&m->release_seq),
                     atomic_load(&m->release_why), atomic_load(&m->parked),
                     atomic_load(&m->config_rev),
                     id[MV_STORE_DIRECTORY], (int)result[MV_STORE_DIRECTORY],
                     id[MV_STORE_STATS], (int)result[MV_STORE_STATS],
                     id[MV_STORE_CONFIG], (int)result[MV_STORE_CONFIG],
                     id[MV_STORE_PASSWORD], (int)result[MV_STORE_PASSWORD],
                     s.links_version, s.who_id, s.who_result, atomic_load(&m->muted),
                     atomic_load(&m->proc_rev), atomic_load(&m->side_open),
                     atomic_load(&m->rec_rev), rec.recording, rec.seconds, rec.files,
                     rec.replaying, rec.replay_seconds, rec.held_seconds, rec.event,
                     rec.result, rec.result_seconds, rec.result_files, s.message_version);
    } else if (strcmp(key, "links") == 0) { /* "version|T2000,R2001" */
        /* the list is written after its version, which is not yet known */
        const int room = 12;
        unsigned version = 0;
        if (buf_len <= room) return -1;
        int len = mv_engine_links(m->engine, buf + room, (size_t)(buf_len - room), &version);
        if (len < 0) return -1;
        char head[16];
        int h = snprintf(head, sizeof(head), "%u|", version);
        memmove(buf + h, buf + room, (size_t)len + 1);
        memcpy(buf, head, (size_t)h);
        n = h + len;
    } else if (strcmp(key, "message") == 0) { /* "count|from|text" */
        n = mv_engine_message(m->engine, buf, (size_t)buf_len);
    } else if (strcmp(key, "who") == 0) { /* "node,keyed,seconds;..." */
        n = mv_engine_who_answers(m->engine, buf, (size_t)buf_len);
    } else if (strcmp(key, "stats") == 0) {
        mv_stats_t s;
        mv_engine_stats(m->engine, &s);
        n = snprintf(buf, (size_t)buf_len,
                     "au=%llu;ad=%llu;wu=%llu;wd=%llu;tu=%llu;td=%llu;pu=%lu;pd=%lu;rs=%lu;"
                     "fd=%lu;late=%u;lost=%u;skip=%u;rtt=%d;secs=%d;txs=%d;load=%d;peak=%d",
                     (unsigned long long)s.audio_up, (unsigned long long)s.audio_down,
                     (unsigned long long)s.wire_up, (unsigned long long)s.wire_down,
                     (unsigned long long)s.total_up, (unsigned long long)s.total_down,
                     s.packets_up, s.packets_down, s.resent, s.frames_down, s.late, s.lost,
                     s.skipped, s.rtt_ms, s.seconds, s.tx_seconds, s.load_permille,
                     s.peak_us);
    }
    return (n >= 0 && n < buf_len) ? n : -1;
}

static int get_error(void *instance, char *buf, int buf_len) {
    (void)instance;
    (void)buf;
    (void)buf_len;
    return 0;
}

static int16_t clip16(float v) {
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)lrintf(v);
}

static void air_stop(movestar_t *m) {
    atomic_store(&m->air_wanted, 0);
    m->air_on = 0;
    mv_recorder_replay_stop(m->recorder);
}

/* A replay on the air presses the key itself, once the silence that leaves room
 * for the announcement has passed, and lets go when the audio runs out. So it
 * gets the same tones, limit and releases as talking. Returns the key to use.
 * Pressing the key, or anything that would end a transmission, ends it. */
static uint32_t air_key(movestar_t *m, uint32_t key, mv_release_t hold, int frames) {
    if (!atomic_load(&m->air_wanted)) {
        m->air_on = 0;
        return key;
    }
    if (key || hold != MV_RELEASE_NONE) {
        air_stop(m);
        return key;
    }
    if (!mv_recorder_replaying(m->recorder)) { /* it has all been sent */
        atomic_store(&m->air_wanted, 0);
        m->air_on = 0;
        return 0;
    }
    if (!m->air_on) {
        m->air_on = 1;
        m->air_id = AIR_KEY | (m->air_id + 1);
        m->air_lead = MV_REC_REPLAY_LEAD;
    }
    if (!m->air_lead) return m->air_id;
    int16_t silence[MV_BLOCK_MAX];
    int n = mv_recorder_replay_read(m->recorder, silence,
                                    m->air_lead < (uint32_t)frames ? (int)m->air_lead : frames);
    m->air_lead -= (uint32_t)n;
    return 0;
}

static void render_block(void *instance, int16_t *out, int frames) {
    movestar_t *m = instance;
    memset(out, 0, (size_t)frames * 2 * sizeof(int16_t));
    if (!m || frames <= 0 || frames > MV_BLOCK_MAX) return;

    unsigned age = atomic_load(&m->host_state_age);
    if (age <= UI_STALL_FRAMES) atomic_store(&m->host_state_age, age + (unsigned)frames);
    int parked = atomic_load(&m->parked);

    mv_release_t hold = MV_RELEASE_NONE;
    if (!mv_engine_ready(m->engine)) hold = MV_RELEASE_NOT_CONNECTED;
    else if (parked) hold = MV_RELEASE_BACKGROUND;
    else if (age > UI_STALL_FRAMES) hold = MV_RELEASE_UI_STALLED;

    m->ptt.style = (mv_key_style_t)atomic_load(&m->key_style);
    m->ptt.level_db = atomic_load(&m->key_db);
    m->ptt.timeout_frames = (uint32_t)atomic_load(&m->tx_limit) * MV_PTT_RATE;
    float tone[MV_BLOCK_MAX];
    uint32_t key = air_key(m, atomic_load(&m->key_id), hold, frames);
    mv_ptt_out_t p = mv_ptt_block(&m->ptt, key, hold, frames, tone);

    /* The mic leaves this function only while transmitting, and never while the
     * key is a replay's. */
    int16_t air[MV_BLOCK_MAX];
    int air_frames = 0;
    if (p.capture && (m->ptt.active_id & AIR_KEY)) {
        air_frames = mv_recorder_replay_read(m->recorder, air, frames);
        /* should the recorder ever lag, silence keeps the transmission whole */
        if (air_frames || mv_recorder_replaying(m->recorder)) {
            memset(air + air_frames, 0, (size_t)(frames - air_frames) * sizeof(int16_t));
            mv_engine_mic(m->engine, air, frames, 1);
        }
    } else if (p.capture && g_host && g_host->mapped_memory) {
        const int16_t *in = (const int16_t *)(g_host->mapped_memory + g_host->audio_in_offset);
        int16_t mono[MV_BLOCK_MAX];
        for (int i = 0; i < frames; i++) mono[i] = in[2 * i]; /* left channel */
        mv_engine_mic(m->engine, mono, frames, 0);
    }
    if (p.end) {
        int forced = m->ptt.release_seq != m->releases_seen;
        mv_engine_mic_end(m->engine, forced ? (int)m->ptt.release_reason : MV_RELEASE_NONE);
    }
    /* a replay that was cut off by the DSP does not carry on locally */
    if (m->ptt.release_seq != m->releases_seen && m->air_on) air_stop(m);
    m->releases_seen = m->ptt.release_seq;

    /* A replay never plays while talking (the speaker feeds the mic) or in the
     * background, where it could not be stopped. */
    if ((m->ptt.state != MV_PTT_IDLE && !m->air_on) || parked) air_stop(m);
    int replaying = mv_recorder_replaying(m->recorder);

    /* A sound when the far end's over has finished playing. Never while keyed:
     * the speaker feeds the mic. */
    int rx_active = mv_engine_rx_active(m->engine);
    if (m->ptt.state != MV_PTT_IDLE || replaying) {
        mv_cue_stop(&m->end_cue);
    } else if (m->rx_was_active && !rx_active && mv_engine_ready(m->engine)) {
        int style = atomic_load(&m->end_style);
        if (style != END_OFF)
            mv_cue_play(&m->end_cue, style == END_CHIRP ? MV_CUE_END_CHIRP : MV_CUE_END_BEEP,
                        atomic_load(&m->end_db));
    }
    m->rx_was_active = rx_active;
    mv_cue_mix(&m->end_cue, frames, tone);

    atomic_store(&m->tx_state, (int)m->ptt.state);
    atomic_store(&m->tx_frames, m->ptt.state == MV_PTT_TX ? m->ptt.tx_frames : 0);
    atomic_store(&m->release_why, (unsigned)m->ptt.release_reason);
    atomic_store(&m->release_seq, m->ptt.release_seq);

    int16_t rx[MV_BLOCK_MAX];
    mv_engine_speaker(m->engine, rx, frames);
    /* The sidetone is heard only through headphones or line out, steadily
     * reported as such by a UI that is still alive. */
    int speaker = atomic_load(&m->speaker) || age > UI_STALL_FRAMES;
    m->headphones_run = mv_headphones_run(m->headphones_run, atomic_load(&m->speaker), age, frames);
    int open = mv_monitor_gate_open(atomic_load(&m->sidetone_on), m->headphones_run);
    atomic_store(&m->side_open, open);
    int16_t side[MV_BLOCK_MAX];
    int got = mv_engine_sidetone(m->engine, side, frames,
                                 open && m->ptt.state == MV_PTT_TX && !m->air_on);
    float side_gain = atomic_load(&m->sidetone_gain);
    for (int i = 0; i < got; i++) tone[i] += (float)side[i] * side_gain;

    /* The recorder takes both directions as they are, before any volume. */
    mv_rec_block_t block;
    memset(&block, 0, sizeof(block));
    block.n = (uint16_t)frames;
    memcpy(block.rx, rx, (size_t)frames * sizeof(int16_t));
    int sent = mv_engine_sent(m->engine, block.tx, frames, m->ptt.state == MV_PTT_TX);
    block.node = mv_engine_node(m->engine, &block.rate);
    block.flags = (uint8_t)((block.node ? MV_REC_CONNECTED : 0) | (rx_active ? MV_REC_RX : 0) |
                            (m->ptt.state == MV_PTT_TX || sent ? MV_REC_TX : 0));
    mv_recorder_block(m->recorder, &block);

    /* A replay is heard at the listening volume, in place of the live audio. One
     * on the air is heard as it is sent; air_key and the capture above read it. */
    int16_t again[MV_BLOCK_MAX];
    const int16_t *heard = air;
    int heard_frames = air_frames;
    if (replaying && !m->air_on) {
        heard = again;
        heard_frames = mv_recorder_replay_read(m->recorder, again, frames);
    } else if (!replaying) {
        mv_recorder_replay_read(m->recorder, NULL, 0); /* discard leftovers */
    }
    float level = powf(10.0f, (float)atomic_load(&m->volume_db) / 20.0f);
    for (int i = 0; i < heard_frames; i++) tone[i] += (float)heard[i] * level;

    /* volume, mute and ducking apply to received audio, not to local sounds */
    float target = powf(10.0f, (float)atomic_load(&m->volume_db) / 20.0f);
    if (parked) target *= powf(10.0f, -(float)atomic_load(&m->duck_db) / 20.0f);
    if (atomic_load(&m->duck_on_tx) && speaker && m->ptt.state != MV_PTT_IDLE) target = 0.0f;
    if (atomic_load(&m->muted) || replaying) target = 0.0f;
    float step = (target - m->rx_gain) / (float)frames;
    for (int i = 0; i < frames; i++) {
        m->rx_gain += step;
        out[2 * i] = out[2 * i + 1] = clip16((float)rx[i] * m->rx_gain + tone[i]);
    }
    m->rx_gain = target;
}

static plugin_api_v2_t g_api = {
    .api_version = MOVE_PLUGIN_API_VERSION_2,
    .create_instance = create_instance,
    .destroy_instance = destroy_instance,
    .on_midi = on_midi,
    .set_param = set_param,
    .get_param = get_param,
    .get_error = get_error,
    .render_block = render_block,
};

plugin_api_v2_t *move_plugin_init_v2(const host_api_v1_t *host) {
    g_host = host;
    return &g_api;
}
