/* The plugin against a fake host, with the login step stubbed out. Calls to a
 * real node are in tests/net. */
#include "check.h"
#include "plugin_api_v1.h"

#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

plugin_api_v2_t *move_plugin_init_v2(const host_api_v1_t *host);

static uint8_t mailbox[4096];
static plugin_api_v2_t *api;
static void *inst;
static int16_t out[256];

static void quiet(const char *msg) { (void)msg; }
/* As the on-device screen writes: the launch's code first. */
static void set(const char *k, const char *v) {
    static char code[64], all[20000];
    CHECK(api->get_param(inst, "session", code, sizeof(code)) == 32);
    snprintf(all, sizeof(all), "%s %s", code, v);
    api->set_param(inst, k, all);
}

static const char *field(const char *key) {
    static char buf[1024], value[128];
    char want[32], all[1026];
    CHECK(api->get_param(inst, "status", buf, sizeof(buf)) > 0);
    snprintf(want, sizeof(want), ";%s=", key);
    snprintf(all, sizeof(all), ";%s", buf);
    char *p = strstr(all, want);
    CHECK(p);
    p += strlen(want);
    snprintf(value, sizeof(value), "%.*s", (int)strcspn(p, ";"), p);
    return value;
}

static int render_peak(int blocks) {
    int peak = 0;
    for (int b = 0; b < blocks; b++) {
        api->render_block(inst, out, 128);
        for (int i = 0; i < 256; i++) peak = abs(out[i]) > peak ? abs(out[i]) : peak;
        usleep(200);
    }
    return peak;
}

static void wait_for(const char *key, const char *want) {
    for (int i = 0; i < 400; i++) {
        if (strcmp(field(key), want) == 0) return;
        usleep(5000);
    }
    fprintf(stderr, "timed out: %s=%s, have %s\n", key, want, field(key));
    exit(1);
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* Recording through the plugin; what gets recorded is covered by test_recorder
 * and tests/net. */
static void recording(void) {
    char dir[] = "/tmp/mvplugin.XXXXXX", path[600];
    CHECK(mkdtemp(dir));
    inst = api->create_instance(dir, NULL);
    CHECK(inst);
    CHECK(strcmp(field("rec"), "0") == 0 && strcmp(field("rcv"), "0") == 0);
    CHECK(strcmp(field("lo"), "0") == 0 && strcmp(field("ch"), "0") == 0);
    const char *bad[] = {"", "5", "5|", "5|0,500,1,5,15,0", "0|0,500,1,5,15,0,0"};
    for (int i = 0; i < 5; i++) set("rec_config", bad[i]);
    CHECK(strcmp(field("rcv"), "0") == 0);
    set("rec_config", "6|0,500,1,1,15,1,0");
    CHECK(strcmp(field("rcv"), "6") == 0);
    usleep(40000);
    set("rec_config", "7|99,99999,5,99,0,1,0"); /* out of range: defaults */
    CHECK(strcmp(field("rcv"), "7") == 0);

    set("capture", "1");
    wait_for("rr", "4"); /* never connected: nothing to save */
    set("replay", "1");
    for (int i = 0; i < 100 && strcmp(field("lp"), "0") != 0; i++) {
        usleep(5000);
        api->render_block(inst, out, 128);
    }
    CHECK(strcmp(field("lp"), "0") == 0);
    /* on the air with no connection: nothing keys, nothing is left playing */
    set("replay", "2");
    for (int i = 0; i < 100; i++) {
        usleep(1000);
        api->render_block(inst, out, 128);
        CHECK(strcmp(field("tx"), "0") == 0);
    }
    CHECK(strcmp(field("lp"), "0") == 0);

    /* Record without a connection: it is on, and nothing is written */
    set("record", "1");
    wait_for("rec", "1");
    CHECK(strcmp(field("rr"), "1") == 0);
    for (int b = 0; b < 700; b++) {
        api->render_block(inst, out, 128);
        if (b % 20 == 0) usleep(1000);
    }
    usleep(50000); /* the recorder takes the blocks */
    CHECK(strcmp(field("rs"), "0") == 0);
    set("record", "0");
    wait_for("rec", "0");
    CHECK(strcmp(field("rr"), "2") == 0 && strcmp(field("rn"), "0") == 0);

    /* quitting while it is on */
    set("record", "1");
    wait_for("rec", "1");
    for (int b = 0; b < 100; b++) api->render_block(inst, out, 128);
    api->destroy_instance(inst);

    snprintf(path, sizeof(path), "%s/recordings", dir);
    CHECK(rmdir(path) == 0); /* made, and left empty */
    snprintf(path, sizeof(path), "%s/state", dir);
    rmdir(path);
    CHECK(rmdir(dir) == 0);
}

int main(void) {
    host_api_v1_t host = {0};
    host.sample_rate = 44100;
    host.frames_per_block = 128;
    host.mapped_memory = mailbox;
    host.audio_in_offset = MOVE_AUDIO_IN_OFFSET;
    host.log = quiet;
    int16_t *in = (int16_t *)(mailbox + MOVE_AUDIO_IN_OFFSET);
    for (int i = 0; i < 256; i++) in[i] = 20000;

    api = move_plugin_init_v2(&host);
    CHECK(api && api->api_version == 2);
    inst = api->create_instance("/nonexistent", NULL);
    CHECK(inst);
    char small[8];
    CHECK(api->get_param(inst, "status", small, sizeof(small)) == -1);
    CHECK(api->get_param(inst, "nope", small, sizeof(small)) == -1);
    CHECK(strcmp(field("link"), "0") == 0);

    /* writes without this launch's code do nothing at all */
    char code[64], wrong_code[128], second[64];
    CHECK(api->get_param(inst, "session", code, sizeof(code)) == 32);
    CHECK(strspn(code, "0123456789abcdef") == 32);
    api->set_param(inst, "mute", "1");
    api->set_param(inst, "mute", " 1");
    api->set_param(inst, "mute", "");
    api->set_param(inst, "mute", code);
    snprintf(wrong_code, sizeof(wrong_code), "%s1", code); /* no space */
    api->set_param(inst, "mute", wrong_code);
    snprintf(wrong_code, sizeof(wrong_code), "%.31s 1", code); /* a digit short */
    api->set_param(inst, "mute", wrong_code);
    snprintf(wrong_code, sizeof(wrong_code), "%s 1", code);
    wrong_code[31] = wrong_code[31] == '0' ? '1' : '0';
    api->set_param(inst, "mute", wrong_code);
    CHECK(strcmp(field("mu"), "0") == 0);
    const char *acts[] = {"connect", "config", "proc", "record", "capture", "replay", "dtmf",
                          "save_config", "save_password", "dir_update", "dir_stats", "who"};
    for (size_t i = 0; i < sizeof(acts) / sizeof(acts[0]); i++)
        api->set_param(inst, acts[i], "506316");
    usleep(100000);
    CHECK(strcmp(field("link"), "0") == 0 && strcmp(field("rec"), "0") == 0);
    CHECK(strcmp(field("wq"), "0") == 0 && strcmp(field("cfs"), "0") == 0);
    snprintf(wrong_code, sizeof(wrong_code), "%s 1", code);
    api->set_param(inst, "mute", wrong_code);
    CHECK(strcmp(field("mu"), "1") == 0);
    set("mute", "0");
    /* another launch, another code, and the old one is no use there */
    void *first = inst;
    inst = api->create_instance("/nonexistent", NULL);
    CHECK(inst && api->get_param(inst, "session", second, sizeof(second)) == 32);
    CHECK(strcmp(code, second) != 0);
    api->set_param(inst, "mute", wrong_code);
    CHECK(strcmp(field("mu"), "0") == 0);
    api->destroy_instance(inst);
    inst = first;

    /* what a web page is given: one JSON object, a revision that moves only
     * when something does, and never the code */
    static char web[40000], again[40000], poll[64], before[64];
    CHECK(api->get_param(inst, "rui_poll", before, sizeof(before)) > 0);
    CHECK(api->get_param(inst, "rui_poll", poll, sizeof(poll)) > 0 && !strcmp(poll, before));
    CHECK(api->get_param(inst, "state", web, sizeof(web)) > 0);
    CHECK(web[0] == '{' && web[strlen(web) - 1] == '}');
    CHECK(strstr(web, "\"link\":0,") && strstr(web, "\"muted\":0,"));
    CHECK(strstr(web, "\"links\":\"\"}"));
    CHECK(strtoul(strstr(web, "\"rui_rev\":") + 10, NULL, 10) == strtoul(before, NULL, 10));
    CHECK(!strstr(web, code));
    api->set_param(inst, "mute", "1"); /* refused: counted, nothing else */
    CHECK(api->get_param(inst, "rui_poll", poll, sizeof(poll)) > 0);
    CHECK(strtoul(poll, NULL, 10) > strtoul(before, NULL, 10));
    CHECK(api->get_param(inst, "state", again, sizeof(again)) > 0);
    CHECK(strstr(again, "\"muted\":0,") && !strstr(again, "\"refused\":0,"));
    set("mute", "1");
    CHECK(api->get_param(inst, "state", again, sizeof(again)) > 0);
    CHECK(strstr(again, "\"muted\":1,"));
    set("mute", "0");
    CHECK(api->get_param(inst, "state", small, sizeof(small)) == -1);

    /* the link screens, with no call: empty lists, plain figures, and a talker
     * query that says it is not connected */
    static char big[40000];
    CHECK(api->get_param(inst, "links", big, sizeof(big)) == 2 && strcmp(big, "0|") == 0);
    CHECK(api->get_param(inst, "links", small, sizeof(small)) == -1);
    CHECK(api->get_param(inst, "who", big, sizeof(big)) == 0);
    CHECK(api->get_param(inst, "stats", big, sizeof(big)) > 0);
    CHECK(strstr(big, "au=0;") && strstr(big, "rtt=-1;"));
    set("who", "12");
    wait_for("wq", "12");
    CHECK(strcmp(field("wr"), "3") == 0);
    set("dtmf", "*3x1999#");
    CHECK(strcmp(field("mu"), "0") == 0);
    set("mute", "1");
    CHECK(strcmp(field("mu"), "1") == 0);
    set("mute", "0");
    CHECK(strcmp(field("mu"), "0") == 0);

    /* processing settings are acknowledged once taken, bad ones not at all */
    const char *chain = "0,0,0,120,0,1000,0,1,3000,0,0,-20,3,10,150,0,0,-18,20,0,-3";
    char proc[600];
    CHECK(strcmp(field("prc"), "0") == 0);
    snprintf(proc, sizeof(proc), "31|%s|%s|0,-10|1", chain, chain);
    set("proc", proc);
    wait_for("prc", "31");
    const char *wrong[] = {"", "32", "32|", "32|1|2|3|4", "0|"};
    for (int i = 0; i < 5; i++) set("proc", wrong[i]);
    snprintf(proc, sizeof(proc), "0|%s|%s|0,-10|1", chain, chain);
    set("proc", proc);
    usleep(50000);
    CHECK(strcmp(field("prc"), "31") == 0);

    /* the sidetone gate: only when on, and headphones reported steadily */
    snprintf(proc, sizeof(proc), "33|%s|%s|1,-10|1", chain, chain);
    set("proc", proc);
    wait_for("prc", "33");
    const struct { const char *state; int open; } gate[] = {
        {"0,0,1", 0}, {"0,0", 0}, {"0,0,x", 0}, {"0,0,0", 1}, {"0,0,1", 0}};
    for (int g = 0; g < 5; g++) {
        for (int i = 0; i < 20; i++) { /* 1.2 s, with reports every 60 ms */
            set("host_state", gate[g].state);
            for (int b = 0; b < 20; b++) api->render_block(inst, out, 128);
        }
        CHECK(atoi(field("sg")) == gate[g].open);
    }
    /* it waits for the jack report to settle, closes at once, and closes if
     * the UI goes quiet */
    set("host_state", "0,0,0");
    for (int b = 0; b < 100; b++) api->render_block(inst, out, 128); /* 290 ms */
    CHECK(strcmp(field("sg"), "0") == 0);
    for (int i = 0; i < 12; i++) {
        set("host_state", "0,0,0");
        for (int b = 0; b < 40; b++) api->render_block(inst, out, 128);
    }
    CHECK(strcmp(field("sg"), "1") == 0);
    for (int b = 0; b < 200; b++) api->render_block(inst, out, 128); /* 580 ms silence */
    CHECK(strcmp(field("sg"), "0") == 0);

    /* downloads and writes report back by id; here the module folder cannot
     * be written to and there is no curl */
    CHECK(strcmp(field("dbs"), "0") == 0);
    set("dir_update", "7|");
    wait_for("dbs", "7");
    CHECK(strcmp(field("dbr"), "6") == 0);
    set("save_config", "8|{\"callsign\":\"N0CALL\"}");
    wait_for("cfs", "8");
    CHECK(strcmp(field("cfr"), "6") == 0);
    set("save_password", "9|x\ny");
    wait_for("pws", "9");
    CHECK(strcmp(field("pwr"), "5") == 0);
    set("dir_stats", "10|not a node");
    wait_for("sts", "10");
    CHECK(strcmp(field("str"), "5") == 0);
    set("dir_stats", "11");
    set("dir_stats", "|506316");
    set("dir_stats", "0|506316");
    usleep(150000);
    CHECK(strcmp(field("sts"), "10") == 0);

    /* keyed while not connected: silence out, no transmit, now or later */
    set("host_state", "0,1");
    CHECK(render_peak(100) == 0);
    CHECK(strcmp(field("tx"), "0") == 0 && strcmp(field("rel"), "0") == 0);

    /* nonsense is ignored */
    set("connect", "12");
    set("connect", "abc123");
    set("connect", "0123456");
    set("host_state", "x");
    set("bogus", "1");
    usleep(30000);
    CHECK(strcmp(field("link"), "0") == 0 && strcmp(field("ev"), "0") == 0);

    /* settings arrive in one write and are acknowledged by revision */
    CHECK(strcmp(field("cfg"), "0") == 0 && strcmp(field("codec"), "") == 0);
    set("config", "7|0,-6|1,-15,2,-25|g722,ulaw");
    CHECK(strcmp(field("cfg"), "7") == 0);
    const char *bad[] = {"", "8", "8|1,0|0,-20,0,-20|", "8|1,0|0,-20,0,-20|nope", "8|1,0|0|ulaw",
                         "x|1,0|0,-20,0,-20|ulaw", "8|1|0,-20,0,-20|ulaw"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        set("config", bad[i]);
        CHECK(strcmp(field("cfg"), "7") == 0);
    }
    set("config", "9|99,99|99,500,-3,0|ulaw"); /* out of range: defaults */
    CHECK(strcmp(field("cfg"), "9") == 0);

    /* a failing login is reported, and nothing keys */
    set("connect", "506316");
    wait_for("msg", "No test node");
    CHECK(strcmp(field("link"), "0") == 0 && strcmp(field("failed"), "1") == 0);
    CHECK(strcmp(field("node"), "506316") == 0);

    /* disconnect abandons a login in progress */
    setenv("MV_TEST_DIAL_DELAY_MS", "5000", 1);
    set("connect", "506318");
    wait_for("link", "1");
    set("disconnect", "1");
    wait_for("link", "0");
    CHECK(strcmp(field("msg"), "Disconnected") == 0 && strcmp(field("failed"), "0") == 0);

    /* a node that never answers: unload still hangs up and returns quickly */
    setenv("MV_TEST_DIAL_DELAY_MS", "0", 1);
    setenv("MV_TEST_NODE_HOST", "127.0.0.1", 1);
    setenv("MV_TEST_NODE_PORT", "9", 1);
    setenv("MV_TEST_TOKEN", "t", 1);
    set("connect", "506316");
    wait_for("link", "2");
    set("host_state", "0,2");
    CHECK(render_peak(50) == 0);
    double t0 = now();
    api->destroy_instance(inst);
    CHECK(now() - t0 < 1.5);

    /* unload while a login is still running */
    setenv("MV_TEST_DIAL_DELAY_MS", "60000", 1);
    inst = api->create_instance("/x", NULL);
    set("connect", "506316");
    wait_for("link", "1");
    t0 = now();
    api->destroy_instance(inst);
    CHECK(now() - t0 < 1.5);

    for (int i = 0; i < 20; i++) api->destroy_instance(api->create_instance("/x", NULL));

    recording();
    puts("ok");
    return 0;
}
