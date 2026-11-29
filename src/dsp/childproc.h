/* Run a child process: bytes in on stdin, bytes out on stdout, with a timeout
 * and a cancel flag. Blocking; never call from the audio callback. */
#ifndef MV_SPAWN_H
#define MV_SPAWN_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    MV_SPAWN_EXITED = 0, /* child finished; see exit_code */
    MV_SPAWN_FAILED,     /* could not start */
    MV_SPAWN_TIMEOUT,    /* killed after timeout_ms */
    MV_SPAWN_CANCELLED,  /* killed because *cancel became true */
    MV_SPAWN_SIGNALED    /* child died from a signal */
} mv_spawn_status_t;

typedef struct {
    mv_spawn_status_t status;
    int exit_code;   /* -1 if unknown */
    size_t out_len;  /* bytes stored in out (out is NUL-terminated) */
    int truncated;   /* child produced more than out_cap - 1 bytes */
} mv_spawn_result_t;

mv_spawn_result_t mv_spawn(const char *path, char *const argv[],
                           const void *in, size_t in_len,
                           char *out, size_t out_cap,
                           int timeout_ms, const atomic_bool *cancel);

#endif
