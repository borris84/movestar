#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "resolve.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
/* order matters: these need the headers above */
#include <arpa/nameser.h>
#include <resolv.h>
#include <stdio.h>
#include <string.h>

#define TYPE_A 1
#define TYPE_SRV 33
#define CLASS_IN 1

int mv_node_number_valid(const char *node) {
    size_t n = strlen(node);
    if (n < 4 || n > 7) return 0;
    return strspn(node, "0123456789") == n;
}

static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

/* Decode a (possibly compressed) name at *off into out, advancing *off past its
 * in-place encoding. Only hostname characters are accepted. */
static int read_name(const uint8_t *msg, size_t len, size_t *off, char *out, size_t cap) {
    size_t pos = *off, n = 0;
    int jumps = 0, advanced = 0;
    for (;;) {
        if (pos >= len) return 0;
        uint8_t l = msg[pos];
        if ((l & 0xC0) == 0xC0) {
            if (pos + 1 >= len || ++jumps > 16) return 0;
            if (!advanced) {
                *off = pos + 2;
                advanced = 1;
            }
            pos = (size_t)((l & 0x3F) << 8) | msg[pos + 1];
            continue;
        }
        if (l & 0xC0) return 0;
        pos++;
        if (l == 0) break;
        if (pos + l > len) return 0;
        if (out) {
            if (n + l + 2 > cap) return 0;
            if (n) out[n++] = '.';
            for (uint8_t i = 0; i < l; i++) {
                char c = (char)msg[pos + i];
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_'))
                    return 0;
                out[n++] = c;
            }
        }
        pos += l;
    }
    if (!advanced) *off = pos;
    if (out) out[n] = '\0';
    return 1;
}

typedef int (*record_fn)(const uint8_t *msg, size_t len, uint16_t type,
                         size_t rdata, uint16_t rdlen, void *ctx);

static int walk_answers(const uint8_t *msg, size_t len, record_fn fn, void *ctx) {
    if (len < 12 || !(msg[2] & 0x80) || (msg[3] & 0x0F) != 0) return 0;
    unsigned questions = be16(msg + 4), answers = be16(msg + 6);
    size_t off = 12;
    for (unsigned i = 0; i < questions; i++) {
        if (!read_name(msg, len, &off, NULL, 0) || off + 4 > len) return 0;
        off += 4;
    }
    for (unsigned i = 0; i < answers; i++) {
        if (!read_name(msg, len, &off, NULL, 0) || off + 10 > len) return 0;
        uint16_t type = be16(msg + off), cls = be16(msg + off + 2);
        uint16_t rdlen = be16(msg + off + 8);
        off += 10;
        if (off + rdlen > len) return 0;
        if (cls == CLASS_IN && !fn(msg, len, type, off, rdlen, ctx)) return 0;
        off += rdlen;
    }
    return 1;
}

typedef struct {
    mv_srv_t *best;
    int found;
} srv_ctx_t;

static int on_srv(const uint8_t *msg, size_t len, uint16_t type, size_t rd,
                  uint16_t rdlen, void *ctx) {
    srv_ctx_t *s = ctx;
    if (type != TYPE_SRV || rdlen < 7) return 1;
    mv_srv_t r;
    r.priority = be16(msg + rd);
    r.weight = be16(msg + rd + 2);
    r.port = be16(msg + rd + 4);
    size_t off = rd + 6;
    if (!read_name(msg, len, &off, r.target, sizeof(r.target))) return 0;
    if (r.port == 0 || r.target[0] == '\0') return 1;
    if (!s->found || r.priority < s->best->priority ||
        (r.priority == s->best->priority && r.weight > s->best->weight)) {
        *s->best = r;
        s->found = 1;
    }
    return 1;
}

int mv_dns_parse_srv(const uint8_t *msg, size_t len, mv_srv_t *out) {
    srv_ctx_t s = {out, 0};
    return walk_answers(msg, len, on_srv, &s) && s.found;
}

typedef struct {
    char *out;
    int found;
} a_ctx_t;

static int on_a(const uint8_t *msg, size_t len, uint16_t type, size_t rd,
                uint16_t rdlen, void *ctx) {
    (void)len;
    a_ctx_t *a = ctx;
    if (type == TYPE_A && rdlen == 4 && !a->found) {
        snprintf(a->out, 16, "%u.%u.%u.%u", msg[rd], msg[rd + 1], msg[rd + 2], msg[rd + 3]);
        a->found = 1;
    }
    return 1;
}

int mv_dns_parse_a(const uint8_t *msg, size_t len, char out[16]) {
    a_ctx_t a = {out, 0};
    return walk_answers(msg, len, on_a, &a) && a.found;
}

static int fail(char *err, size_t cap, const char *why) {
    snprintf(err, cap, "%s", why);
    return 0;
}

int mv_resolve_node(const char *node, mv_endpoint_t *out, char *err, size_t err_cap) {
    if (!mv_node_number_valid(node)) return fail(err, err_cap, "Bad node number");

    struct __res_state state;
    memset(&state, 0, sizeof(state));
    if (res_ninit(&state) != 0) return fail(err, err_cap, "Resolver unavailable");
    /* Bound the wait so unloading the module can never hang for long. */
    state.retrans = 2;
    state.retry = 2;

    char name[96];
    uint8_t reply[1500];
    mv_srv_t srv;
    int ok = 0;

    snprintf(name, sizeof(name), "_iax._udp.%s.nodes.allstarlink.org", node);
    int n = res_nquery(&state, name, CLASS_IN, TYPE_SRV, reply, sizeof(reply));
    if (n <= 0 || (size_t)n > sizeof(reply) || !mv_dns_parse_srv(reply, (size_t)n, &srv)) {
        fail(err, err_cap, "Node not found in DNS");
    } else {
        n = res_nquery(&state, srv.target, CLASS_IN, TYPE_A, reply, sizeof(reply));
        if (n <= 0 || (size_t)n > sizeof(reply) ||
            !mv_dns_parse_a(reply, (size_t)n, out->address)) {
            fail(err, err_cap, "No address for node");
        } else {
            memcpy(out->target, srv.target, sizeof(out->target));
            out->port = srv.port;
            ok = 1;
        }
    }
    res_nclose(&state);
    return ok;
}
