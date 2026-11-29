/* Movestar: Schwung plugin entry points.
 *
 * render_block, set_param and get_param run on the audio callback: no I/O, no
 * allocation, no locks, no logging. All threads belong to the engine and are
 * made and joined in create_instance and destroy_instance. */
#include "engine.h"
#include "plugin_api_v1.h"
#include "ptt.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The UI repeats its report about every 200 ms. Silence this long means it has
 * stalled or died, and a held or latched key must not stay on the air. */
#define UI_STALL_FRAMES (MV_PTT_RATE * 3 / 2)
#define DUCK_12DB 0.25119f

typedef struct {
    mv_engine_t *engine;

    /* from set_param */
    atomic_int parked, duck;
    atomic_uint key_id, host_state_age;

    /* from render_block */
    atomic_int tx_state;
    atomic_uint tx_frames, release_seq, release_why;

    /* render_block private */
    mv_ptt_t ptt;
    float rx_gain;
} movestar_t;

static const host_api_v1_t *g_host = NULL;

/* Never call from the audio callback. */
static void mv_log(const char *msg) {
    char buf[256];
    snprintf(buf, sizeof(buf), "movestar: %s", msg);
    if (g_host && g_host->log) g_host->log(buf);
    else fprintf(stderr, "%s\n", buf);
}

static void *create_instance(const char *module_dir, const char *json_defaults) {
    (void)json_defaults;
    movestar_t *m = calloc(1, sizeof(*m));
    if (!m) return NULL;
    mv_ptt_init(&m->ptt);
    m->rx_gain = 1.0f;
    atomic_store(&m->duck, 1);
    atomic_store(&m->host_state_age, UI_STALL_FRAMES + 1);
    m->engine = mv_engine_create(module_dir ? module_dir : ".", mv_log);
    if (!m->engine) {
        mv_log("could not start the engine");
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
    mv_log("instance destroyed");
    free(m);
}

static void on_midi(void *instance, const uint8_t *msg, int len, int source) {
    (void)instance;
    (void)msg;
    (void)len;
    (void)source;
}

/* Names "load", "unload" and "__ready" belong to Schwung; never use them. */
static void set_param(void *instance, const char *key, const char *val) {
    movestar_t *m = instance;
    if (!m || !key || !val) return;

    if (strcmp(key, "host_state") == 0) { /* "parked,key_id" */
        if ((val[0] == '0' || val[0] == '1') && val[1] == ',') {
            unsigned long id = strtoul(val + 2, NULL, 10);
            atomic_store(&m->parked, val[0] == '1');
            atomic_store(&m->key_id, (unsigned)id);
            atomic_store(&m->host_state_age, 0);
        }
    } else if (strcmp(key, "connect") == 0) {
        mv_engine_connect(m->engine, val);
    } else if (strcmp(key, "disconnect") == 0) {
        atomic_store(&m->key_id, 0);
        mv_engine_disconnect(m->engine);
    } else if (strcmp(key, "duck") == 0) {
        atomic_store(&m->duck, val[0] == '1');
    }
}

static int get_param(void *instance, const char *key, char *buf, int buf_len) {
    movestar_t *m = instance;
    if (!m || !key || !buf || buf_len <= 0) return -1;
    int n = -1;
    if (strcmp(key, "module_id") == 0) {
        n = snprintf(buf, (size_t)buf_len, "movestar");
    } else if (strcmp(key, "status") == 0) {
        mv_status_t s;
        mv_engine_status(m->engine, &s);
        /* ';' and '=' delimit the string */
        for (char *p = s.message; *p; p++)
            if (*p == ';' || *p == '=') *p = ' ';
        n = snprintf(buf, (size_t)buf_len,
                     "link=%d;ready=%d;rx=%d;failed=%d;ev=%u;node=%s;msg=%s;"
                     "tx=%d;txs=%u;rel=%u;why=%u;parked=%d;duck=%d",
                     (int)s.link, s.ready, s.rx, s.failed, s.event, s.node, s.message,
                     atomic_load(&m->tx_state),
                     atomic_load(&m->tx_frames) / MV_PTT_RATE, atomic_load(&m->release_seq),
                     atomic_load(&m->release_why), atomic_load(&m->parked),
                     atomic_load(&m->duck));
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

    float tone[MV_BLOCK_MAX];
    mv_ptt_out_t p = mv_ptt_block(&m->ptt, atomic_load(&m->key_id), hold, frames, tone);

    /* The mic leaves this function only while transmitting. */
    if (p.capture && g_host && g_host->mapped_memory) {
        const int16_t *in = (const int16_t *)(g_host->mapped_memory + g_host->audio_in_offset);
        int16_t mono[MV_BLOCK_MAX];
        for (int i = 0; i < frames; i++) mono[i] = in[2 * i]; /* left channel */
        mv_engine_mic(m->engine, mono, frames);
    }
    if (p.end) mv_engine_mic_end(m->engine);

    atomic_store(&m->tx_state, (int)m->ptt.state);
    atomic_store(&m->tx_frames, m->ptt.state == MV_PTT_TX ? m->ptt.tx_frames : 0);
    atomic_store(&m->release_why, (unsigned)m->ptt.release_reason);
    atomic_store(&m->release_seq, m->ptt.release_seq);

    int16_t rx[MV_BLOCK_MAX];
    mv_engine_speaker(m->engine, rx, frames);
    float target = (parked && atomic_load(&m->duck)) ? DUCK_12DB : 1.0f;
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
