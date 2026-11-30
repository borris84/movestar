#include "choice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINES 200

int mv_choose_codec(const mv_codec_list_t *wanted, uint32_t refused, uint32_t remembered) {
    for (int i = 0; i < wanted->count; i++)
        if (!((refused | remembered) & (1u << wanted->id[i]))) return wanted->id[i];
    for (int i = 0; i < wanted->count; i++)
        if (!(refused & (1u << wanted->id[i]))) return wanted->id[i];
    return -1;
}

typedef struct {
    char node[16];
    int codec;
    int64_t at;
} entry_t;

/* One "node codec time" per line. Stale and unreadable lines are dropped. */
static int read_all(const char *path, int64_t now, entry_t *e) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int n = 0;
    char line[128], node[16], key[16];
    long long at;
    while (n < MAX_LINES && fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%15s %15s %lld", node, key, &at) != 3) continue;
        int id = mv_codec_by_key(key, strlen(key));
        if (id < 0 || at > now || now - at >= MV_REFUSAL_SECONDS) continue;
        memcpy(e[n].node, node, sizeof(node));
        e[n].codec = id;
        e[n].at = at;
        n++;
    }
    fclose(f);
    return n;
}

uint32_t mv_refusals_load(const char *path, const char *node, int64_t now) {
    static entry_t e[MAX_LINES];
    uint32_t mask = 0;
    int n = read_all(path, now, e);
    for (int i = 0; i < n; i++)
        if (strcmp(e[i].node, node) == 0) mask |= 1u << e[i].codec;
    return mask;
}

static void rewrite(const char *path, const char *node, mv_codec_id_t id, int64_t now, int add) {
    static entry_t e[MAX_LINES];
    int n = read_all(path, now, e);
    char tmp[600];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return;
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    /* the oldest lines go first when full */
    int skip = add && n >= MAX_LINES ? n - MAX_LINES + 1 : 0;
    for (int i = skip; i < n; i++) {
        if (e[i].codec == (int)id && strcmp(e[i].node, node) == 0) continue;
        fprintf(f, "%s %s %lld\n", e[i].node, mv_codec_info((mv_codec_id_t)e[i].codec)->key,
                (long long)e[i].at);
    }
    if (add) fprintf(f, "%s %s %lld\n", node, mv_codec_info(id)->key, (long long)now);
    if (fclose(f) != 0 || rename(tmp, path) != 0) remove(tmp);
}

void mv_refusals_add(const char *path, const char *node, mv_codec_id_t id, int64_t now) {
    rewrite(path, node, id, now, 1);
}

void mv_refusals_clear(const char *path, const char *node, mv_codec_id_t id, int64_t now) {
    if (mv_refusals_load(path, node, now) & (1u << id)) rewrite(path, node, id, now, 0);
}
