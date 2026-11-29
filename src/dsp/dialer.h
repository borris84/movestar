/* Everything needed before a call can be placed: credentials, the node's
 * address and a one-time token. Blocking; runs on the job thread. */
#ifndef MV_DIALER_H
#define MV_DIALER_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MV_IAX_USER "allstar-public"
#define MV_IAX_SECRET "allstar"

typedef struct {
    char address[16]; /* dotted IPv4 */
    uint16_t port;
    char callsign[16];
    char token[65];
} mv_dial_info_t;

/* Returns 1 on success; otherwise 0 with a message for the user in err.
 * log receives details that are safe to record (never password or token). */
int mv_dial_prepare(const char *module_dir, const char *node, const atomic_bool *cancel,
                    mv_dial_info_t *out, char *err, size_t err_cap,
                    void (*log)(const char *msg));

#endif
