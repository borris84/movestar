#include "check.h"
#include "childproc.h"

#include <signal.h>
#include <stdbool.h>
#include <time.h>

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static mv_spawn_result_t sh(const char *script, const char *in, size_t in_len,
                            char *out, size_t cap, int timeout_ms,
                            const atomic_bool *cancel) {
    char *argv[] = {"sh", "-c", (char *)script, NULL};
    return mv_spawn("/bin/sh", argv, in, in_len, out, cap, timeout_ms, cancel);
}

int main(void) {
    char out[64];

    mv_spawn_result_t r = sh("cat", "hello", 5, out, sizeof(out), 3000, NULL);
    CHECK(r.status == MV_SPAWN_EXITED && r.exit_code == 0 && !r.truncated);
    CHECK(r.out_len == 5 && strcmp(out, "hello") == 0);

    r = sh("exit 7", NULL, 0, out, sizeof(out), 3000, NULL);
    CHECK(r.status == MV_SPAWN_EXITED && r.exit_code == 7 && r.out_len == 0);

    r = sh("i=0; while [ $i -lt 500 ]; do printf 0123456789; i=$((i+1)); done", NULL, 0,
           out, sizeof(out), 10000, NULL);
    CHECK(r.status == MV_SPAWN_EXITED && r.truncated && r.out_len == sizeof(out) - 1);
    CHECK(out[sizeof(out) - 1] == '\0');

    /* a child that exits without reading must not raise SIGPIPE here */
    static char big[1 << 20];
    memset(big, 'x', sizeof(big));
    signal(SIGPIPE, SIG_DFL);
    r = sh("exit 0", big, sizeof(big), out, sizeof(out), 3000, NULL);
    CHECK(r.status == MV_SPAWN_EXITED);

    double t0 = now();
    r = sh("exec sleep 30", NULL, 0, out, sizeof(out), 200, NULL);
    CHECK(r.status == MV_SPAWN_TIMEOUT && now() - t0 < 3.0);

    /* closes stdout early but keeps running: the timeout still applies */
    t0 = now();
    r = sh("exec >&-; exec sleep 30", NULL, 0, out, sizeof(out), 200, NULL);
    CHECK(r.status == MV_SPAWN_TIMEOUT && now() - t0 < 3.0);

    atomic_bool cancel = true;
    t0 = now();
    r = sh("exec sleep 30", NULL, 0, out, sizeof(out), 30000, &cancel);
    CHECK(r.status == MV_SPAWN_CANCELLED && now() - t0 < 3.0);

    /* the child gets a minimal environment */
    setenv("LD_PRELOAD_MARKER", "leaked", 1);
    r = sh("printf %s \"${LD_PRELOAD_MARKER:-clean}\"", NULL, 0, out, sizeof(out), 3000, NULL);
    CHECK(strcmp(out, "clean") == 0);

    char *argv[] = {"nope", NULL};
    r = mv_spawn("/nonexistent/nope", argv, NULL, 0, out, sizeof(out), 1000, NULL);
    CHECK(r.status == MV_SPAWN_FAILED || r.exit_code == 127);

    /* a host that ignores SIGCHLD loses the exit code but keeps the output */
    signal(SIGCHLD, SIG_IGN);
    r = sh("printf abc", NULL, 0, out, sizeof(out), 3000, NULL);
    CHECK(r.status == MV_SPAWN_EXITED && strcmp(out, "abc") == 0);

    puts("ok");
    return 0;
}
