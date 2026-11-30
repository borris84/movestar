/* Saving and downloading, with a script standing in for curl. */
#include "check.h"
#include "secret.h"
#include "store.h"

#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char dir[256], curl_path[300], logs[8192];

static void keep(const char *msg) {
    if (strlen(logs) + strlen(msg) + 2 < sizeof(logs)) {
        strcat(logs, msg);
        strcat(logs, "\n");
    }
}

static const char *path(const char *name) {
    static char p[4][600];
    static int k;
    k = (k + 1) % 4;
    snprintf(p[k], sizeof(p[k]), "%s/%s", dir, name);
    return p[k];
}

static void put(const char *name, const char *text) {
    FILE *f = fopen(path(name), "w");
    CHECK(f);
    fputs(text, f);
    fclose(f);
}

static const char *get(const char *name) {
    static char buf[20000];
    buf[0] = '\0';
    FILE *f = fopen(path(name), "r");
    if (!f) return NULL;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static int mode_of(const char *name) {
    struct stat st;
    return stat(path(name), &st) == 0 ? (int)(st.st_mode & 0777) : -1;
}

static unsigned next_id = 1;

static mv_store_result_t ask(mv_store_t *s, mv_store_kind_t kind, const char *arg) {
    unsigned id = ++next_id, done;
    mv_store_result_t r;
    while (!mv_store_request(s, kind, id, arg)) usleep(1000);
    for (int i = 0; i < 2000; i++) {
        mv_store_status(s, kind, &done, &r);
        if (done == id) return r;
        usleep(2000);
    }
    CHECK(!"request never finished");
    return MV_STORE_NONE;
}

/* What the fake curl should do next. */
static void reply(const char *http, const char *body) {
    put("fake.http", http);
    put("fake.body", body);
}

int main(void) {
    snprintf(dir, sizeof(dir), "/tmp/mvstore.XXXXXX");
    CHECK(mkdtemp(dir));
    snprintf(curl_path, sizeof(curl_path), "%s/curl", dir);
    char script[2048];
    snprintf(script, sizeof(script),
             "#!/bin/sh\n"
             "printf '%%s\\n' \"$@\" > '%s/fake.args'\n"
             "out=''\n"
             "while [ $# -gt 0 ]; do [ \"$1\" = --output ] && out=$2; shift; done\n"
             "code=$(cat '%s/fake.http')\n"
             "[ \"$code\" = exit ] && exit 60\n"
             "[ \"$code\" = 304 ] || cp '%s/fake.body' \"$out\"\n"
             "printf %%s \"$code\"\n",
             dir, dir, dir);
    put("curl", script);
    CHECK(chmod(curl_path, 0755) == 0);

    mv_secret_device_files("/nonexistent", "/nonexistent");
    mv_store_options_t opt = {curl_path, "/the/ca.pem", 200};
    mv_store_t *s = mv_store_create(dir, &opt, keep);
    CHECK(s);
    unsigned id;
    mv_store_result_t r;
    mv_store_status(s, MV_STORE_CONFIG, &id, &r);
    CHECK(id == 0 && r == MV_STORE_NONE);
    CHECK(!mv_store_request(s, MV_STORE_CONFIG, 0, "{}"));
    static char huge[MV_STORE_ARG_MAX + 2];
    memset(huge, 'a', sizeof(huge) - 1);
    CHECK(!mv_store_request(s, MV_STORE_CONFIG, 1, huge));

    /* settings: only a JSON object, written whole, readable */
    CHECK(ask(s, MV_STORE_CONFIG, "{\"callsign\":\"N0CALL\",\"favorites\":\"2000 | Hub\\n\"}") ==
          MV_STORE_OK);
    CHECK(strstr(get("config.json"), "2000 | Hub"));
    CHECK(mode_of("config.json") == 0644);
    CHECK(ask(s, MV_STORE_CONFIG, "{\"callsign\":") == MV_STORE_REJECTED);
    CHECK(ask(s, MV_STORE_CONFIG, "") == MV_STORE_REJECTED);
    CHECK(strstr(get("config.json"), "2000 | Hub"));
    CHECK(access(path("config.json.new"), F_OK) != 0);

    /* password: private file, exact characters, never logged. Without hardware
     * numbers it can only be kept as typed. */
    const char *secret = "Zq9 \"x'\\|~`%$";
    CHECK(ask(s, MV_STORE_PASSWORD, secret) == MV_STORE_OK);
    CHECK(strcmp(get("secrets/password.txt"), secret) == 0);
    CHECK(mode_of("secrets/password.txt") == 0600 && mode_of("secrets") == 0700);
    CHECK(ask(s, MV_STORE_PASSWORD, "") == MV_STORE_REJECTED);
    CHECK(ask(s, MV_STORE_PASSWORD, "two\nlines") == MV_STORE_REJECTED);
    huge[MV_PASSWORD_MAX + 1] = '\0';
    CHECK(ask(s, MV_STORE_PASSWORD, huge) == MV_STORE_REJECTED);
    huge[MV_PASSWORD_MAX] = '\0';
    CHECK(ask(s, MV_STORE_PASSWORD, huge) == MV_STORE_OK);
    CHECK(strlen(get("secrets/password.txt")) == MV_PASSWORD_MAX);
    CHECK(!strstr(logs, "Zq9") && !strstr(logs, "two") && !strstr(logs, "aaaa"));
    /* a replaced file is private again even if someone loosened it */
    CHECK(chmod(path("secrets/password.txt"), 0644) == 0);
    CHECK(ask(s, MV_STORE_PASSWORD, "next") == MV_STORE_OK);
    CHECK(mode_of("secrets/password.txt") == 0600);

    /* with them it is sealed, whoever wrote it */
    static char serial_path[300], card_path[300];
    snprintf(serial_path, sizeof(serial_path), "%s", path("serial"));
    snprintf(card_path, sizeof(card_path), "%s", path("cid"));
    put("serial", "10000000abcdef01\n");
    put("cid", "1b534d4531364742200123456789ab00\n");
    mv_secret_device_files(serial_path, card_path);
    char opened[300];
    CHECK(ask(s, MV_STORE_PASSWORD, secret) == MV_STORE_OK);
    const char *kept = get("secrets/password.txt");
    CHECK(mv_secret_is_sealed(kept, strlen(kept)) && !strstr(kept, "Zq9"));
    CHECK(mv_secret_open(kept, strlen(kept), opened, sizeof(opened)) == MV_SECRET_OK);
    CHECK(strcmp(opened, secret) == 0);
    CHECK(mode_of("secrets/password.txt") == 0600);
    put("secrets/password.txt", "from the web page\n"); /* as Schwung Manager writes it */
    int sealed = 0;
    for (int i = 0; i < 100 && !sealed; i++) {
        usleep(50000);
        kept = get("secrets/password.txt");
        sealed = mv_secret_is_sealed(kept, strlen(kept));
    }
    CHECK(sealed && mode_of("secrets/password.txt") == 0600);
    CHECK(mv_secret_open(kept, strlen(kept), opened, sizeof(opened)) == MV_SECRET_OK);
    CHECK(strcmp(opened, "from the web page") == 0);
    CHECK(!strstr(logs, "Zq9") && !strstr(logs, "web page"));
    static char before_idle[MV_SECRET_FILE_MAX];
    snprintf(before_idle, sizeof(before_idle), "%s", kept);
    usleep(1500000);
    CHECK(strcmp(get("secrets/password.txt"), before_idle) == 0); /* sealed once */
    mv_secret_device_files("/nonexistent", "/nonexistent");

    /* node directory */
    static char db[4000];
    for (int i = 0; i < 20; i++)
        snprintf(db + strlen(db), sizeof(db) - strlen(db),
                 "%d|N0CALL|Description|Somewhere\n", 2000 + i);
    reply("200", db);
    CHECK(ask(s, MV_STORE_DIRECTORY, "") == MV_STORE_OK);
    CHECK(strcmp(get("state/nodedb.txt"), db) == 0);
    const char *args = get("fake.args");
    CHECK(strncmp(args, "-q\n", 3) == 0); /* before anything a .curlrc could add */
    CHECK(strstr(args, "--cacert\n/the/ca.pem\n") && strstr(args, "--proto\n=https\n"));
    CHECK(strstr(args, MV_DIRECTORY_URL "\n"));
    CHECK(!strstr(args, "\n-k\n") && !strstr(args, "--insecure") && !strstr(args, "--location"));
    CHECK(!strstr(args, "--time-cond"));
    /* next time it asks only for something newer */
    reply("304", "");
    CHECK(ask(s, MV_STORE_DIRECTORY, "") == MV_STORE_UNCHANGED);
    CHECK(strstr(get("fake.args"), "--time-cond\n"));
    CHECK(strcmp(get("state/nodedb.txt"), db) == 0);
    /* error pages, truncation and failures never replace a good copy */
    static char page[4000];
    for (int i = 0; i < 40; i++) strcat(page, "<html>Service unavailable</html>\n");
    reply("200", page);
    CHECK(ask(s, MV_STORE_DIRECTORY, "") == MV_STORE_FAILED);
    reply("200", "2000|A|B|C\n");
    CHECK(ask(s, MV_STORE_DIRECTORY, "") == MV_STORE_FAILED);
    reply("500", db);
    CHECK(ask(s, MV_STORE_DIRECTORY, "") == MV_STORE_FAILED);
    reply("429", db);
    CHECK(ask(s, MV_STORE_DIRECTORY, "") == MV_STORE_LIMITED);
    reply("exit", "");
    CHECK(ask(s, MV_STORE_DIRECTORY, "") == MV_STORE_FAILED);
    CHECK(strcmp(get("state/nodedb.txt"), db) == 0);
    CHECK(access(path("state/nodedb.txt.download"), F_OK) != 0);

    /* node status: digits only reach the address */
    reply("200", "{\"node\":{}}");
    CHECK(ask(s, MV_STORE_STATS, "506316") == MV_STORE_OK);
    CHECK(strstr(get("fake.args"), MV_STATS_URL "506316\n"));
    CHECK(strcmp(get("state/stats.json"), "{\"node\":{}}") == 0);
    put("fake.args", "untouched");
    const char *bad[] = {"", "12", "5063160000", "2000/../x", "2000?a=b", "-o"};
    for (int i = 0; i < 6; i++) CHECK(ask(s, MV_STORE_STATS, bad[i]) == MV_STORE_REJECTED);
    CHECK(strcmp(get("fake.args"), "untouched") == 0);
    reply("404", "[]");
    CHECK(ask(s, MV_STORE_STATS, "999999") == MV_STORE_NOT_FOUND);
    reply("429", "");
    CHECK(ask(s, MV_STORE_STATS, "999999") == MV_STORE_LIMITED);
    CHECK(strcmp(get("state/stats.json"), "{\"node\":{}}") == 0);

    mv_store_destroy(s);

    /* no curl at all, and unloading during a download */
    opt.curl_path = "/nonexistent/curl";
    s = mv_store_create(dir, &opt, keep);
    CHECK(ask(s, MV_STORE_DIRECTORY, "") == MV_STORE_FAILED);
    mv_store_destroy(s);
    put("curl", "#!/bin/sh\nexec sleep 30\n");
    opt.curl_path = curl_path;
    s = mv_store_create(dir, &opt, keep);
    CHECK(mv_store_request(s, MV_STORE_DIRECTORY, 5, ""));
    usleep(200000);
    /* a save does not wait behind a slow download */
    time_t before = time(NULL);
    CHECK(ask(s, MV_STORE_CONFIG, "{\"callsign\":\"W1AW\"}") == MV_STORE_OK);
    CHECK(time(NULL) - before <= 2);
    /* and one made just before quitting is still written */
    CHECK(mv_store_request(s, MV_STORE_CONFIG, 6, "{\"callsign\":\"LAST\"}"));
    CHECK(mv_store_request(s, MV_STORE_PASSWORD, 7, "also last"));
    before = time(NULL);
    mv_store_destroy(s);
    CHECK(time(NULL) - before <= 2);
    CHECK(strstr(get("config.json"), "LAST"));
    CHECK(strcmp(get("secrets/password.txt"), "also last") == 0);

    char cmd[300];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    CHECK(system(cmd) == 0);
    puts("ok");
    return 0;
}
