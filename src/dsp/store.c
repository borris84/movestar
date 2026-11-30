#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "store.h"
#include "appauth.h"
#include "childproc.h"
#include "json.h"
#include "resolve.h"
#include "secret.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define IDLE_MS 50
#define SEAL_EVERY 20 /* idle turns between looks at the password file: about 1 s */
#define DIRECTORY_MIN_BYTES 100000
#define DIRECTORY_MAX_BYTES "8000000"
#define STATS_MAX_BYTES "2000000"

/* A request slot: free, being written, waiting, being taken. */
enum { SLOT_FREE = 0, SLOT_WRITING, SLOT_WAITING, SLOT_TAKING };

typedef struct {
    atomic_int state;
    unsigned id;
    size_t len;
    char *arg;
} slot_t;

struct mv_store {
    char module_dir[512], curl[512], ca[600];
    size_t directory_min;
    void (*log)(const char *msg);
    pthread_t writer, loader; /* saves never wait behind downloads */
    int writer_started, loader_started;
    atomic_bool running, cancel;
    slot_t slot[MV_STORE_KINDS];
    char args[MV_STORE_KINDS][MV_STORE_ARG_MAX];
    _Atomic uint64_t done[MV_STORE_KINDS]; /* id << 32 | result */
};

static void note(mv_store_t *s, const char *what, const char *detail) {
    char line[200];
    snprintf(line, sizeof(line), "%s: %s", what, detail);
    if (s->log) s->log(line);
}

static int write_all(int fd, const char *data, size_t len) {
    while (len) {
        ssize_t n = write(fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        data += n;
        len -= (size_t)n;
    }
    return 1;
}

/* Replace path in one step, so a reader sees the old file or the new one. */
static int replace_file(const char *path, const char *data, size_t len, mode_t mode) {
    char tmp[700];
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return 0;
    int ok = fchmod(fd, mode) == 0 && write_all(fd, data, len) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (ok) ok = rename(tmp, path) == 0;
    if (!ok) unlink(tmp);
    return ok;
}

static mv_store_result_t save_config(mv_store_t *s, const char *json, size_t len) {
    char ignored[4];
    if (mv_json_get(json, len, "callsign", ignored, sizeof(ignored)) == MV_JSON_INVALID)
        return MV_STORE_REJECTED;
    char path[600];
    snprintf(path, sizeof(path), "%s/config.json", s->module_dir);
    return replace_file(path, json, len, 0644) ? MV_STORE_OK : MV_STORE_FAILED;
}

static void password_path(const mv_store_t *s, char *path, size_t cap) {
    snprintf(path, cap, "%s/secrets/password.txt", s->module_dir);
}

/* Sealed if the device has what it takes, as typed if not. */
static int write_password(mv_store_t *s, const char *password, size_t len) {
    char path[640], sealed[MV_SEALED_LEN + 1];
    password_path(s, path, sizeof(path));
    if (mv_secret_seal(password, len, sealed))
        return replace_file(path, sealed, MV_SEALED_LEN, 0600);
    note(s, "password", "kept as typed, no hardware numbers to seal it with");
    return replace_file(path, password, len, 0600);
}

/* The password file's text, or -1 if there is none that could be a password. */
static long read_password_file(const char *path, char *out, size_t cap) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n;
    do n = read(fd, out, cap);
    while (n < 0 && errno == EINTR);
    close(fd);
    return n > 0 && (size_t)n < cap ? (long)n : -1;
}

/* Seal a password the settings page has written as typed. */
static void seal_pending(mv_store_t *s) {
    char path[640], now[MV_SECRET_FILE_MAX + 1], again[MV_SECRET_FILE_MAX + 1];
    char sealed[MV_SEALED_LEN + 1];
    password_path(s, path, sizeof(path));
    long n = read_password_file(path, now, sizeof(now));
    if (n < 0 || mv_secret_is_sealed(now, (size_t)n)) return;
    size_t len = (size_t)n;
    while (len && (now[len - 1] == '\n' || now[len - 1] == '\r')) len--;
    if (mv_secret_seal(now, len, sealed)) {
        /* not over a newer one that arrived while sealing */
        if (read_password_file(path, again, sizeof(again)) == n &&
            memcmp(now, again, (size_t)n) == 0)
            note(s, "seal password",
                 replace_file(path, sealed, MV_SEALED_LEN, 0600) ? "ok" : "failed");
        mv_wipe(again, sizeof(again));
    }
    mv_wipe(now, sizeof(now));
}

static mv_store_result_t save_password(mv_store_t *s, const char *password, size_t len) {
    if (!len || len > MV_PASSWORD_MAX) return MV_STORE_REJECTED;
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)password[i] < 0x20 || password[i] == 0x7f) return MV_STORE_REJECTED;
    char dir[600];
    snprintf(dir, sizeof(dir), "%s/secrets", s->module_dir);
    struct stat st;
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) return MV_STORE_FAILED;
    if (lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return MV_STORE_FAILED;
    chmod(dir, 0700);
    return write_password(s, password, len) ? MV_STORE_OK : MV_STORE_FAILED;
}

/* GET url into path, certificate verified. Returns the HTTP status, or 0.
 * newer_than makes the request conditional on that file's date. */
static int fetch(mv_store_t *s, const char *url, const char *path, const char *max_bytes,
                 const char *max_seconds, const char *newer_than) {
    const char *args[32];
    int n = 0;
    /* -q first: no .curlrc can turn certificate checking off. Never -k. */
    const char *fixed[] = {"curl",          "-q",          "--silent",
                           "--cacert",      s->ca,         "--proto",
                           "=https",        "--compressed", "--connect-timeout",
                           "5",             "--max-time",  max_seconds,
                           "--max-filesize", max_bytes,    "--remote-time",
                           "--output",      path,          "--write-out",
                           "%{http_code}"};
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++) args[n++] = fixed[i];
    if (newer_than) {
        args[n++] = "--time-cond";
        args[n++] = newer_than;
    }
    args[n++] = url;
    args[n] = NULL;
    unlink(path);
    char out[32] = "";
    mv_spawn_result_t r = mv_spawn(s->curl, (char *const *)args, NULL, 0, out, sizeof(out),
                                   (atoi(max_seconds) + 5) * 1000, &s->cancel);
    if (r.status != MV_SPAWN_EXITED || r.exit_code != 0) {
        char detail[64];
        snprintf(detail, sizeof(detail), "curl status %d, exit %d", (int)r.status, r.exit_code);
        note(s, "download failed", detail);
        return 0;
    }
    return atoi(out);
}

/* A plausible directory: big enough, and nearly every line "node|...". */
static int directory_ok(const char *path, size_t min_bytes) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t bytes = 0, lines = 0, good = 0;
    int c, at_start = 1, digits = 0, shaped = 0;
    while ((c = fgetc(f)) != EOF) {
        bytes++;
        if (at_start) digits = shaped = 0, at_start = 0;
        if (c == '\n') {
            lines++;
            good += (size_t)shaped;
            at_start = 1;
        } else if (!shaped && digits >= 0) {
            if (isdigit(c)) digits++;
            else if (c == '|' && digits) shaped = 1;
            else digits = -1;
        }
    }
    fclose(f);
    return bytes >= min_bytes && lines && good * 10 >= lines * 9;
}

static mv_store_result_t get_directory(mv_store_t *s) {
    char path[600], tmp[620];
    snprintf(path, sizeof(path), "%s/state/nodedb.txt", s->module_dir);
    snprintf(tmp, sizeof(tmp), "%s.download", path);
    int have = access(path, R_OK) == 0;
    int http = fetch(s, MV_DIRECTORY_URL, tmp, DIRECTORY_MAX_BYTES, "90", have ? path : NULL);
    mv_store_result_t result = MV_STORE_FAILED;
    if (http == 304 && have) result = MV_STORE_UNCHANGED;
    else if (http == 429) result = MV_STORE_LIMITED;
    else if (http == 200 && directory_ok(tmp, s->directory_min) && rename(tmp, path) == 0)
        result = MV_STORE_OK;
    unlink(tmp);
    return result;
}

static mv_store_result_t get_stats(mv_store_t *s, const char *node) {
    if (!mv_node_number_valid(node)) return MV_STORE_REJECTED;
    char url[128], path[600], tmp[620];
    snprintf(url, sizeof(url), "%s%.7s", MV_STATS_URL, node); /* checked above */
    snprintf(path, sizeof(path), "%s/state/stats.json", s->module_dir);
    snprintf(tmp, sizeof(tmp), "%s.download", path);
    int http = fetch(s, url, tmp, STATS_MAX_BYTES, "15", NULL);
    mv_store_result_t result = MV_STORE_FAILED;
    if (http == 404) result = MV_STORE_NOT_FOUND;
    else if (http == 429) result = MV_STORE_LIMITED;
    else if (http == 200 && rename(tmp, path) == 0) result = MV_STORE_OK;
    unlink(tmp);
    return result;
}

static void run(mv_store_t *s, mv_store_kind_t kind, const char *arg, size_t len,
                unsigned id) {
    mv_store_result_t r = MV_STORE_FAILED;
    const char *what = "";
    switch (kind) {
    case MV_STORE_DIRECTORY: r = get_directory(s); what = "node directory"; break;
    case MV_STORE_STATS: r = get_stats(s, arg); what = "node status"; break;
    case MV_STORE_CONFIG: r = save_config(s, arg, len); what = "save settings"; break;
    case MV_STORE_PASSWORD: r = save_password(s, arg, len); what = "save password"; break;
    default: break;
    }
    static const char *const TEXT[] = {"none",    "ok",      "unchanged", "not found",
                                       "limited", "refused", "failed"};
    note(s, what, TEXT[r]); /* never the argument */
    atomic_store(&s->done[kind], ((uint64_t)id << 32) | (uint64_t)r);
}

static void thread_setup(const char *name) {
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
#else
    (void)name;
#endif
}

/* Do the waiting request of this kind, if there is one. */
static int serve(mv_store_t *s, mv_store_kind_t kind, char *work) {
    slot_t *q = &s->slot[kind];
    int waiting = SLOT_WAITING;
    if (!atomic_compare_exchange_strong(&q->state, &waiting, SLOT_TAKING)) return 0;
    size_t len = q->len;
    unsigned id = q->id;
    memcpy(work, q->arg, len + 1);
    mv_wipe(q->arg, len);
    atomic_store(&q->state, SLOT_FREE);
    run(s, kind, work, len, id);
    mv_wipe(work, len);
    return 1;
}

static void idle(void) {
    struct timespec ts = {0, IDLE_MS * 1000000L};
    nanosleep(&ts, NULL);
}

static void *writer_main(void *arg) {
    mv_store_t *s = arg;
    thread_setup("movestar-save");
    char work[MV_STORE_ARG_MAX];
    int turns = 0;
    for (;;) {
        /* read first: what was asked before quitting is still written */
        int running = atomic_load(&s->running);
        int worked = serve(s, MV_STORE_PASSWORD, work);
        worked |= serve(s, MV_STORE_CONFIG, work);
        if (!running) break;
        if (turns-- <= 0) {
            seal_pending(s);
            turns = SEAL_EVERY;
        }
        if (!worked) idle();
    }
    return NULL;
}

static void *loader_main(void *arg) {
    mv_store_t *s = arg;
    thread_setup("movestar-get");
    char work[MV_STORE_ARG_MAX];
    while (atomic_load(&s->running))
        if (!serve(s, MV_STORE_STATS, work) && !serve(s, MV_STORE_DIRECTORY, work)) idle();
    return NULL;
}

mv_store_t *mv_store_create(const char *module_dir, const mv_store_options_t *options,
                            void (*log)(const char *msg)) {
    mv_store_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    snprintf(s->module_dir, sizeof(s->module_dir), "%s", module_dir);
    snprintf(s->curl, sizeof(s->curl), "%s",
             options && options->curl_path ? options->curl_path : MV_CURL_PATH);
    if (options && options->ca_path)
        snprintf(s->ca, sizeof(s->ca), "%s", options->ca_path);
    else
        snprintf(s->ca, sizeof(s->ca), "%s/certs/cacert.pem", module_dir);
    s->directory_min = options && options->directory_min_bytes ? options->directory_min_bytes
                                                               : DIRECTORY_MIN_BYTES;
    s->log = log;
    for (int i = 0; i < MV_STORE_KINDS; i++) s->slot[i].arg = s->args[i];
    char state[560];
    snprintf(state, sizeof(state), "%s/state", s->module_dir);
    mkdir(state, 0700);
    atomic_store(&s->running, true);
    s->writer_started = pthread_create(&s->writer, NULL, writer_main, s) == 0;
    s->loader_started = pthread_create(&s->loader, NULL, loader_main, s) == 0;
    if (!s->writer_started || !s->loader_started) {
        mv_store_destroy(s);
        return NULL;
    }
    return s;
}

void mv_store_destroy(mv_store_t *s) {
    if (!s) return;
    atomic_store(&s->running, false);
    atomic_store(&s->cancel, true);
    if (s->writer_started) pthread_join(s->writer, NULL);
    if (s->loader_started) pthread_join(s->loader, NULL);
    mv_wipe(s->args, sizeof(s->args));
    free(s);
}

int mv_store_request(mv_store_t *s, mv_store_kind_t kind, unsigned id, const char *arg) {
    if ((unsigned)kind >= MV_STORE_KINDS || !id || !arg) return 0;
    size_t len = strnlen(arg, MV_STORE_ARG_MAX);
    if (len >= MV_STORE_ARG_MAX) return 0;
    slot_t *q = &s->slot[kind];
    int state = SLOT_FREE;
    if (!atomic_compare_exchange_strong(&q->state, &state, SLOT_WRITING)) {
        state = SLOT_WAITING;
        if (!atomic_compare_exchange_strong(&q->state, &state, SLOT_WRITING)) return 0;
    }
    memcpy(q->arg, arg, len + 1);
    q->len = len;
    q->id = id;
    atomic_store(&q->state, SLOT_WAITING);
    return 1;
}

void mv_store_status(const mv_store_t *s, mv_store_kind_t kind, unsigned *id,
                     mv_store_result_t *result) {
    uint64_t v = (unsigned)kind < MV_STORE_KINDS ? atomic_load(&s->done[kind]) : 0;
    *id = (unsigned)(v >> 32);
    *result = (mv_store_result_t)(v & 0xff);
}
