/* Stands in for dialer.c in tests: no credentials, DNS or login. The target
 * comes from the environment. */
#include "dialer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int mv_dial_prepare(const char *module_dir, const char *node, const atomic_bool *cancel,
                    mv_dial_info_t *out, char *err, size_t err_cap,
                    void (*log)(const char *msg)) {
    (void)module_dir;
    (void)node;
    (void)log;
    memset(out, 0, sizeof(*out));
    const char *delay = getenv("MV_TEST_DIAL_DELAY_MS");
    for (int ms = delay ? atoi(delay) : 0; ms > 0; ms -= 10) {
        if (atomic_load(cancel)) {
            snprintf(err, err_cap, "Cancelled");
            return 0;
        }
        struct timespec ts = {0, 10 * 1000000L};
        nanosleep(&ts, NULL);
    }
    const char *host = getenv("MV_TEST_NODE_HOST"), *port = getenv("MV_TEST_NODE_PORT"),
               *token = getenv("MV_TEST_TOKEN"), *call = getenv("MV_TEST_CALL");
    if (!host || !port || !token) {
        snprintf(err, err_cap, "No test node");
        return 0;
    }
    snprintf(out->address, sizeof(out->address), "%s", host);
    out->port = (uint16_t)atoi(port);
    snprintf(out->token, sizeof(out->token), "%s", token);
    snprintf(out->callsign, sizeof(out->callsign), "%s", call ? call : "N0CALL");
    return 1;
}
