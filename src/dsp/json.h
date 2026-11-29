/* Just enough JSON for flat top-level objects: the App Auth response and
 * Schwung's config.json. Not for the audio callback. */
#ifndef MV_JSON_H
#define MV_JSON_H

#include <stddef.h>

typedef enum {
    MV_JSON_INVALID = -1, /* not a well-formed JSON object */
    MV_JSON_MISSING = 0,
    MV_JSON_STRING,
    MV_JSON_TRUE,
    MV_JSON_FALSE,
    MV_JSON_NULL,
    MV_JSON_OTHER,    /* number, array or object */
    MV_JSON_TOO_LONG  /* string value does not fit in out */
} mv_json_type_t;

/* Look up `key` among the top-level members of the object in `json`. The whole
 * object is validated. For strings the unescaped value is written to `out`. */
mv_json_type_t mv_json_get(const char *json, size_t len, const char *key,
                           char *out, size_t out_cap);

/* Escape `in` for use inside a JSON string. Returns the length written, or -1
 * if it does not fit. */
int mv_json_escape(const char *in, char *out, size_t out_cap);

#endif
