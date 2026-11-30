/* Test driver: the real plugin (with the login step stubbed) under a fake host
 * that renders audio in real time. Commands arrive one per line on stdin. */
#include "plugin_api_v1.h"

#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

plugin_api_v2_t *move_plugin_init_v2(const host_api_v1_t *host);

static uint8_t mailbox[4096];
static plugin_api_v2_t *api;
static void *inst;
static unsigned key_id, parked;
static double mic_hz, mic_amp, mic_phase, mic_noise;
static unsigned noise_seed = 1, speaker = 1;
static FILE *rec;
static int stalled;

static void host_log(const char *m) { fprintf(stderr, "[plugin] %s\n", m); }

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* As the on-device screen writes: the launch's code first. */
static void set(const char *key, const char *value) {
    static char code[64], all[1200];
    if (!code[0] && api->get_param(inst, "session", code, sizeof(code)) != 32) exit(1);
    snprintf(all, sizeof(all), "%s %s", code, value);
    api->set_param(inst, key, all);
}

static void run(int ms) {
    int16_t *in = (int16_t *)(mailbox + MOVE_AUDIO_IN_OFFSET);
    int16_t out[256];
    uint64_t period = 128ull * 1000000000ull / 44100ull, next = now_ns();
    uint64_t until = next + (uint64_t)ms * 1000000ull, report = 0;
    char state[32];
    while (next < until) {
        if (!stalled && next >= report) { /* what ui.js does */
            snprintf(state, sizeof(state), "%u,%u,%u", parked, key_id, speaker);
            set("host_state", state);
            report = next + 200000000ull;
        }
        for (int i = 0; i < 128; i++) {
            noise_seed = noise_seed * 1103515245u + 12345u;
            double hiss = mic_noise * ((int)(noise_seed >> 16) - 32768) / 32768.0;
            int16_t v = (int16_t)(mic_amp * sin(mic_phase) + hiss);
            mic_phase += 2 * M_PI * mic_hz / 44100.0;
            in[2 * i] = v;
            in[2 * i + 1] = 0; /* only the left channel may be used */
        }
        api->render_block(inst, out, 128);
        if (rec)
            for (int i = 0; i < 128; i++) fwrite(&out[2 * i], 2, 1, rec);
        next += period;
        struct timespec at = {(time_t)(next / 1000000000ull), (long)(next % 1000000000ull)};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL);
    }
}

int main(void) {
    static host_api_v1_t host;
    host.sample_rate = 44100;
    host.frames_per_block = 128;
    host.mapped_memory = mailbox;
    host.audio_in_offset = MOVE_AUDIO_IN_OFFSET;
    host.log = host_log;
    api = move_plugin_init_v2(&host);
    const char *dir = getenv("MV_TEST_MODULE_DIR");
    inst = api->create_instance(dir ? dir : "/tmp", NULL);
    if (!inst) return 1;

    char line[1024];
    while (fgets(line, sizeof(line), stdin)) {
        char cmd[32] = "", arg[900] = "";
        sscanf(line, "%31s %899[^\n]", cmd, arg);
        if (strcmp(cmd, "connect") == 0) set("connect", arg);
        else if (strcmp(cmd, "disconnect") == 0) set("disconnect", "1");
        else if (strcmp(cmd, "config") == 0) set("config", arg);
        else if (strcmp(cmd, "key") == 0) key_id = (unsigned)atoi(arg);
        else if (strcmp(cmd, "parked") == 0) parked = (unsigned)atoi(arg);
        else if (strcmp(cmd, "stall") == 0) stalled = atoi(arg);
        else if (strcmp(cmd, "mic") == 0) sscanf(arg, "%lf %lf", &mic_hz, &mic_amp);
        else if (strcmp(cmd, "noise") == 0) mic_noise = atof(arg);
        else if (strcmp(cmd, "speaker") == 0) speaker = (unsigned)atoi(arg);
        else if (strcmp(cmd, "proc") == 0) set("proc", arg);
        else if (strcmp(cmd, "run") == 0) run(atoi(arg));
        else if (strcmp(cmd, "dtmf") == 0 || strcmp(cmd, "who") == 0 || strcmp(cmd, "mute") == 0 ||
                 strcmp(cmd, "rec_config") == 0 || strcmp(cmd, "record") == 0 ||
                 strcmp(cmd, "capture") == 0 || strcmp(cmd, "replay") == 0)
            set(cmd, arg);
        else if (strcmp(cmd, "get") == 0) { /* replies with that parameter instead */
            static char value[40000];
            if (api->get_param(inst, arg, value, sizeof(value)) < 0) value[0] = '\0';
            printf("%s\n", value);
            fflush(stdout);
            continue;
        }
        else if (strcmp(cmd, "rec") == 0) {
            if (rec) fclose(rec);
            rec = strcmp(arg, "off") ? fopen(arg, "wb") : NULL;
        } else if (strcmp(cmd, "quit") == 0) break;
        char status[1024] = "";
        api->get_param(inst, "status", status, sizeof(status));
        printf("%s\n", status);
        fflush(stdout);
    }
    if (rec) fclose(rec);
    api->destroy_instance(inst);
    printf("bye\n");
    return 0;
}
