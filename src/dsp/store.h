/* Downloads and file writes on behalf of the UI: the node directory, a node's
 * live status, the settings file and the password.
 *
 * Two worker threads do the work, one saving and one downloading. The saving one
 * also seals a password the settings page wrote (secret.h). Functions marked "audio" never block and are
 * for the audio callback. Only the two addresses below are ever fetched. */
#ifndef MV_STORE_H
#define MV_STORE_H

#include <stddef.h>

#define MV_DIRECTORY_URL "https://allmondb.allstarlink.org/allmondb.php"
#define MV_STATS_URL "https://stats.allstarlink.org/api/stats/" /* + node */
#define MV_STORE_ARG_MAX 16384
#define MV_PASSWORD_MAX 64 /* ASL002 */

typedef enum {
    MV_STORE_DIRECTORY = 0, /* arg ignored -> state/nodedb.txt */
    MV_STORE_STATS,         /* arg: node number -> state/stats.json */
    MV_STORE_CONFIG,        /* arg: the whole config.json */
    MV_STORE_PASSWORD,      /* arg: the password -> secrets/password.txt, sealed */
    MV_STORE_KINDS
} mv_store_kind_t;

typedef enum {
    MV_STORE_NONE = 0,
    MV_STORE_OK,
    MV_STORE_UNCHANGED, /* the directory has not changed since last time */
    MV_STORE_NOT_FOUND, /* no status for that node */
    MV_STORE_LIMITED,   /* the server asks us to slow down */
    MV_STORE_REJECTED,  /* the argument was not acceptable */
    MV_STORE_FAILED
} mv_store_result_t;

typedef struct {
    const char *curl_path;        /* NULL: Schwung's curl */
    const char *ca_path;          /* NULL: <module_dir>/certs/cacert.pem */
    size_t directory_min_bytes;   /* 0: 100000. Smaller downloads are refused */
} mv_store_options_t;

typedef struct mv_store mv_store_t;

mv_store_t *mv_store_create(const char *module_dir, const mv_store_options_t *options,
                            void (*log)(const char *msg));
/* Cancels any download and joins the thread. */
void mv_store_destroy(mv_store_t *s);

/* audio. Ask for work; id (nonzero) comes back with the result. A request still
 * waiting is replaced by a newer one of the same kind. Returns 0 only if the
 * worker is taking the previous one at this instant, or arg is too long. */
int mv_store_request(mv_store_t *s, mv_store_kind_t kind, unsigned id, const char *arg);

/* audio. The most recently finished request of a kind. */
void mv_store_status(const mv_store_t *s, mv_store_kind_t kind, unsigned *id,
                     mv_store_result_t *result);

#endif
