#include "json.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MAX_DEPTH 16

typedef struct {
    const char *p, *end;
} cursor_t;

static void skip_ws(cursor_t *c) {
    while (c->p < c->end &&
           (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n'))
        c->p++;
}

static int hex4(cursor_t *c, uint32_t *out) {
    uint32_t v = 0;
    if (c->end - c->p < 4) return 0;
    for (int i = 0; i < 4; i++) {
        char ch = *c->p++;
        v <<= 4;
        if (ch >= '0' && ch <= '9') v |= (uint32_t)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') v |= (uint32_t)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') v |= (uint32_t)(ch - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

/* Where unescaped string bytes go. `overflow` is set instead of truncating. */
typedef struct {
    char *buf;
    size_t cap, len;
    int overflow;
} sink_t;

static void put(sink_t *s, char ch) {
    if (!s) return;
    if (s->len + 1 < s->cap) s->buf[s->len++] = ch;
    else s->overflow = 1;
}

static void put_utf8(sink_t *s, uint32_t cp) {
    if (cp < 0x80) {
        put(s, (char)cp);
    } else if (cp < 0x800) {
        put(s, (char)(0xC0 | (cp >> 6)));
        put(s, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        put(s, (char)(0xE0 | (cp >> 12)));
        put(s, (char)(0x80 | ((cp >> 6) & 0x3F)));
        put(s, (char)(0x80 | (cp & 0x3F)));
    } else {
        put(s, (char)(0xF0 | (cp >> 18)));
        put(s, (char)(0x80 | ((cp >> 12) & 0x3F)));
        put(s, (char)(0x80 | ((cp >> 6) & 0x3F)));
        put(s, (char)(0x80 | (cp & 0x3F)));
    }
}

static int parse_string(cursor_t *c, sink_t *s) {
    if (c->p >= c->end || *c->p != '"') return 0;
    c->p++;
    while (c->p < c->end) {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '"') {
            if (s && s->cap) s->buf[s->len] = '\0';
            return 1;
        }
        if (ch < 0x20) return 0;
        if (ch != '\\') {
            put(s, (char)ch);
            continue;
        }
        if (c->p >= c->end) return 0;
        char esc = *c->p++;
        switch (esc) {
        case '"': put(s, '"'); break;
        case '\\': put(s, '\\'); break;
        case '/': put(s, '/'); break;
        case 'b': put(s, '\b'); break;
        case 'f': put(s, '\f'); break;
        case 'n': put(s, '\n'); break;
        case 'r': put(s, '\r'); break;
        case 't': put(s, '\t'); break;
        case 'u': {
            uint32_t cp, lo;
            if (!hex4(c, &cp) || cp == 0) return 0;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                if (c->end - c->p < 2 || c->p[0] != '\\' || c->p[1] != 'u') return 0;
                c->p += 2;
                if (!hex4(c, &lo) || lo < 0xDC00 || lo > 0xDFFF) return 0;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                return 0;
            }
            put_utf8(s, cp);
            break;
        }
        default: return 0;
        }
    }
    return 0;
}

static int literal(cursor_t *c, const char *word) {
    size_t n = strlen(word);
    if ((size_t)(c->end - c->p) < n || memcmp(c->p, word, n) != 0) return 0;
    c->p += n;
    return 1;
}

static int digits(cursor_t *c) {
    const char *start = c->p;
    while (c->p < c->end && *c->p >= '0' && *c->p <= '9') c->p++;
    return c->p > start;
}

static int number(cursor_t *c) {
    if (c->p < c->end && *c->p == '-') c->p++;
    if (!digits(c)) return 0;
    if (c->p < c->end && *c->p == '.') {
        c->p++;
        if (!digits(c)) return 0;
    }
    if (c->p < c->end && (*c->p == 'e' || *c->p == 'E')) {
        c->p++;
        if (c->p < c->end && (*c->p == '+' || *c->p == '-')) c->p++;
        if (!digits(c)) return 0;
    }
    return 1;
}

static int skip_value(cursor_t *c, int depth) {
    if (depth > MAX_DEPTH) return 0;
    skip_ws(c);
    if (c->p >= c->end) return 0;
    char ch = *c->p;
    if (ch == '"') return parse_string(c, NULL);
    if (ch == 't') return literal(c, "true");
    if (ch == 'f') return literal(c, "false");
    if (ch == 'n') return literal(c, "null");
    if (ch != '{' && ch != '[') return number(c);

    char close = ch == '{' ? '}' : ']';
    c->p++;
    skip_ws(c);
    if (c->p < c->end && *c->p == close) {
        c->p++;
        return 1;
    }
    for (;;) {
        if (ch == '{') {
            skip_ws(c);
            if (!parse_string(c, NULL)) return 0;
            skip_ws(c);
            if (c->p >= c->end || *c->p++ != ':') return 0;
        }
        if (!skip_value(c, depth + 1)) return 0;
        skip_ws(c);
        if (c->p >= c->end) return 0;
        char sep = *c->p++;
        if (sep == close) return 1;
        if (sep != ',') return 0;
    }
}

mv_json_type_t mv_json_get(const char *json, size_t len, const char *key,
                           char *out, size_t out_cap) {
    cursor_t c = {json, json + len};
    mv_json_type_t found = MV_JSON_MISSING;
    if (out && out_cap) out[0] = '\0';

    skip_ws(&c);
    if (c.p >= c.end || *c.p++ != '{') return MV_JSON_INVALID;
    skip_ws(&c);
    if (c.p < c.end && *c.p == '}') {
        c.p++;
    } else {
        for (;;) {
            char name[64];
            sink_t ns = {name, sizeof(name), 0, 0};
            skip_ws(&c);
            if (!parse_string(&c, &ns)) return MV_JSON_INVALID;
            skip_ws(&c);
            if (c.p >= c.end || *c.p++ != ':') return MV_JSON_INVALID;
            skip_ws(&c);
            if (c.p >= c.end) return MV_JSON_INVALID;

            if (!ns.overflow && strcmp(name, key) == 0) {
                char first = *c.p;
                if (first == '"') {
                    sink_t vs = {out, out ? out_cap : 0, 0, 0};
                    if (!parse_string(&c, &vs)) return MV_JSON_INVALID;
                    found = vs.overflow ? MV_JSON_TOO_LONG : MV_JSON_STRING;
                    if (vs.overflow && out && out_cap) out[0] = '\0';
                } else {
                    if (!skip_value(&c, 1)) return MV_JSON_INVALID;
                    found = first == 't'   ? MV_JSON_TRUE
                            : first == 'f' ? MV_JSON_FALSE
                            : first == 'n' ? MV_JSON_NULL
                                           : MV_JSON_OTHER;
                }
            } else if (!skip_value(&c, 1)) {
                return MV_JSON_INVALID;
            }

            skip_ws(&c);
            if (c.p >= c.end) return MV_JSON_INVALID;
            char sep = *c.p++;
            if (sep == '}') break;
            if (sep != ',') return MV_JSON_INVALID;
        }
    }
    skip_ws(&c);
    return c.p == c.end ? found : MV_JSON_INVALID;
}

int mv_json_escape(const char *in, char *out, size_t out_cap) {
    size_t n = 0;
    for (; *in; in++) {
        unsigned char ch = (unsigned char)*in;
        char tmp[8];
        const char *rep = tmp;
        if (ch == '"') rep = "\\\"";
        else if (ch == '\\') rep = "\\\\";
        else if (ch < 0x20) snprintf(tmp, sizeof(tmp), "\\u%04x", ch);
        else {
            tmp[0] = (char)ch;
            tmp[1] = '\0';
        }
        size_t r = strlen(rep);
        if (n + r + 1 > out_cap) return -1;
        memcpy(out + n, rep, r);
        n += r;
    }
    if (n + 1 > out_cap) return -1;
    out[n] = '\0';
    return (int)n;
}
