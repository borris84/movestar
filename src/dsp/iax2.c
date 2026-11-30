#include "iax2.h"

#include "md5.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

enum { FT_VOICE = 2, FT_CONTROL = 4, FT_IAX = 6, FT_TEXT = 7, FT_CNG = 10 };

enum {
    IAX_NEW = 1, IAX_PING = 2, IAX_PONG = 3, IAX_ACK = 4, IAX_HANGUP = 5, IAX_REJECT = 6,
    IAX_ACCEPT = 7, IAX_AUTHREQ = 8, IAX_AUTHREP = 9, IAX_INVAL = 10, IAX_LAGRQ = 11,
    IAX_LAGRP = 12, IAX_VNAK = 18, IAX_TXCNT = 23, IAX_TXACC = 24, IAX_CALLTOKEN = 40
};

enum { CTL_HANGUP = 1, CTL_ANSWER = 4, CTL_BUSY = 5, CTL_CONGESTION = 8, CTL_KEY = 12,
       CTL_UNKEY = 13 };

enum {
    IE_CALLED_NUMBER = 1, IE_CALLING_NUMBER = 2, IE_CALLING_NAME = 4, IE_USERNAME = 6,
    IE_CAPABILITY = 8, IE_FORMAT = 9, IE_LANGUAGE = 10, IE_VERSION = 11, IE_ADSICPE = 12,
    IE_AUTHMETHODS = 14, IE_CHALLENGE = 15, IE_MD5_RESULT = 16, IE_CAUSE = 22,
    IE_DATETIME = 31, IE_CALLINGPRES = 38, IE_CALLINGTON = 39, IE_CALLINGTNS = 40,
    IE_CALLTOKEN = 54, IE_CAPABILITY2 = 55, IE_FORMAT2 = 56
};

#define AUTH_MD5 2
#define HEADER 12
#define FIRST_RETRY_MS 500
#define MAX_RETRY_WAIT_MS 4000
#define MAX_TRIES 6
#define CLOSING_MS 1500

static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static void put32(uint8_t *p, uint32_t v) {
    put16(p, (uint16_t)(v >> 16));
    put16(p + 2, (uint16_t)v);
}

typedef struct {
    uint8_t data[MV_IAX_MAX_FRAME - HEADER];
    size_t len;
    int overflow;
} ies_t;

static void ie_raw(ies_t *s, int type, const void *v, size_t n) {
    if (n > 255 || s->len + 2 + n > sizeof(s->data)) {
        s->overflow = 1;
        return;
    }
    s->data[s->len++] = (uint8_t)type;
    s->data[s->len++] = (uint8_t)n;
    if (n) memcpy(s->data + s->len, v, n);
    s->len += n;
}
static void ie_str(ies_t *s, int type, const char *v) { ie_raw(s, type, v, strlen(v)); }
static void ie_u8(ies_t *s, int type, uint8_t v) { ie_raw(s, type, &v, 1); }
static void ie_u16(ies_t *s, int type, uint16_t v) {
    uint8_t b[2];
    put16(b, v);
    ie_raw(s, type, b, 2);
}
static void ie_u32(ies_t *s, int type, uint32_t v) {
    uint8_t b[4];
    put32(b, v);
    ie_raw(s, type, b, 4);
}

/* A 64-bit codec set: a version byte, then big-endian. */
static void ie_format64(ies_t *s, int type, uint64_t v) {
    uint8_t b[9] = {0};
    put32(b + 1, (uint32_t)(v >> 32));
    put32(b + 5, (uint32_t)v);
    ie_raw(s, type, b, sizeof(b));
}

/* The subclass byte of a voice frame holds the codec bit, as its number when it
 * is too big to hold directly. */
static uint8_t subclass_for(uint64_t format) {
    if (format < 128) return (uint8_t)format;
    int bit = 0;
    while (!(format & 1)) format >>= 1, bit++;
    return (uint8_t)(0x80 | bit);
}

static uint64_t format_from_subclass(int sub) {
    return (sub & 0x80) ? 1ull << (sub & 0x3F) : (uint64_t)sub;
}

/* Find an information element; returns its value and sets *n, or NULL. */
static const uint8_t *ie_find(const uint8_t *p, size_t len, int type, size_t *n) {
    size_t i = 0;
    while (i + 2 <= len) {
        size_t l = p[i + 1];
        if (i + 2 + l > len) break;
        if (p[i] == type) {
            *n = l;
            return p + i + 2;
        }
        i += 2 + l;
    }
    *n = 0;
    return NULL;
}

static void copy_text(char *out, size_t cap, const uint8_t *p, size_t n) {
    size_t i = 0;
    for (; i < n && i + 1 < cap && p[i]; i++)
        out[i] = (p[i] >= 32 && p[i] < 127) ? (char)p[i] : ' ';
    out[i] = '\0';
}

static void transmit(mv_iax_t *c, const uint8_t *p, size_t n) {
    c->tx_packets++;
    c->tx_bytes += n;
    c->cb.send(c->cb.ctx, p, n);
}

static void finish(mv_iax_t *c, int failed, const char *reason) {
    if (c->state == MV_IAX_ENDED) return;
    /* while closing, the reason for closing has already been recorded */
    if (c->state != MV_IAX_CLOSING) {
        c->failed = failed;
        snprintf(c->reason, sizeof(c->reason), "%s", reason);
    }
    c->state = MV_IAX_ENDED;
    c->over_active = 0;
    memset(c->window, 0, sizeof(c->window));
    memset(c->secret, 0, sizeof(c->secret));
    memset(c->calling_name, 0, sizeof(c->calling_name));
}

static size_t header(mv_iax_t *c, uint8_t *f, uint32_t ts, uint8_t oseq, int type, int sub) {
    put16(f, (uint16_t)(0x8000 | c->scall));
    put16(f + 2, c->dcall);
    put32(f + 4, ts);
    f[8] = oseq;
    f[9] = c->iseq;
    f[10] = (uint8_t)type;
    f[11] = (uint8_t)sub;
    return HEADER;
}

/* A frame that is retransmitted until acknowledged and uses a sequence number. */
static int send_full(mv_iax_t *c, uint32_t ts, int type, int sub, const void *data, size_t len,
                     uint64_t now) {
    mv_iax_slot_t *s = NULL;
    for (int i = 0; i < MV_IAX_WINDOW; i++)
        if (!c->window[i].used) {
            s = &c->window[i];
            break;
        }
    if (!s || len > sizeof(s->frame) - HEADER) {
        finish(c, 1, "Connection lost");
        return 0;
    }
    size_t n = header(c, s->frame, ts, c->oseq, type, sub);
    if (len) memcpy(s->frame + n, data, len);
    s->len = n + len;
    s->used = 1;
    s->seq = c->oseq++;
    s->sent_ms = now;
    s->wait_ms = FIRST_RETRY_MS;
    s->tries = 1;
    transmit(c, s->frame, s->len);
    return 1;
}

/* ACK, INVAL and VNAK: neither numbered nor retransmitted. */
static void send_bare(mv_iax_t *c, uint32_t ts, int sub) {
    uint8_t f[HEADER];
    header(c, f, ts, c->oseq, FT_IAX, sub);
    transmit(c, f, sizeof(f));
}

static uint32_t elapsed(const mv_iax_t *c, uint64_t now) {
    return (uint32_t)(now - c->start_ms);
}

static int send_iax(mv_iax_t *c, int sub, const ies_t *ies, uint64_t now) {
    return send_full(c, elapsed(c, now), FT_IAX, sub, ies ? ies->data : NULL,
                     ies ? ies->len : 0, now);
}

/* Media-path frames go through the node's jitter buffer in timestamp order, so
 * their timestamps must only ever increase. */
static uint32_t next_media_ts(mv_iax_t *c, uint64_t now) {
    uint32_t ts = elapsed(c, now);
    if (ts <= c->media_ts) ts = c->media_ts + 1;
    c->media_ts = ts;
    return ts;
}

static void send_new(mv_iax_t *c, uint64_t now) {
    ies_t s = {{0}, 0, 0};
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    uint32_t dt = ((uint32_t)((tm.tm_year - 100) & 0x7F) << 25) |
                  ((uint32_t)(tm.tm_mon + 1) << 21) | ((uint32_t)tm.tm_mday << 16) |
                  ((uint32_t)tm.tm_hour << 11) | ((uint32_t)tm.tm_min << 5) |
                  ((uint32_t)tm.tm_sec >> 1);
    /* The node's dialplan reads the target node from the calling number and the
     * login from the calling name; the extension is always "s". */
    ie_u16(&s, IE_VERSION, 2); /* must be first */
    ie_str(&s, IE_CALLED_NUMBER, "s");
    ie_str(&s, IE_CALLING_NUMBER, c->node);
    ie_u8(&s, IE_CALLINGPRES, 0);
    ie_u8(&s, IE_CALLINGTON, 0);
    ie_u16(&s, IE_CALLINGTNS, 0);
    ie_str(&s, IE_CALLING_NAME, c->calling_name);
    ie_str(&s, IE_LANGUAGE, "en");
    ie_str(&s, IE_USERNAME, c->username);
    ie_u32(&s, IE_FORMAT, (uint32_t)c->format);
    ie_format64(&s, IE_FORMAT2, c->format);
    ie_u32(&s, IE_CAPABILITY, (uint32_t)c->format);
    ie_format64(&s, IE_CAPABILITY2, c->format);
    ie_u16(&s, IE_ADSICPE, 2);
    ie_u32(&s, IE_DATETIME, dt);
    ie_raw(&s, IE_CALLTOKEN, c->calltoken, c->calltoken_len);
    if (s.overflow) finish(c, 1, "Login data too long");
    else send_iax(c, IAX_NEW, &s, now);
}

void mv_iax_init(mv_iax_t *c, const mv_iax_callbacks_t *cb) {
    memset(c, 0, sizeof(*c));
    c->cb = *cb;
    c->rtt_ms = -1;
}

static int fits(char *out, size_t cap, const char *in) {
    return in && snprintf(out, cap, "%s", in) < (int)cap;
}

int mv_iax_dial(mv_iax_t *c, const mv_iax_dial_t *d, uint64_t now) {
    mv_iax_callbacks_t cb = c->cb;
    mv_iax_init(c, &cb);
    if (!d->source_call || d->source_call > 0x7FFF || !d->token || !d->format ||
        (d->format & (d->format - 1)) || /* exactly one codec */
        !fits(c->node, sizeof(c->node), d->node) ||
        !fits(c->callsign, sizeof(c->callsign), d->callsign) ||
        !fits(c->username, sizeof(c->username), d->username) ||
        !fits(c->secret, sizeof(c->secret), d->secret) ||
        snprintf(c->calling_name, sizeof(c->calling_name), "%s/%s", d->token, d->callsign) >=
            (int)sizeof(c->calling_name))
        return 0;
    c->scall = d->source_call;
    c->format = d->format;
    c->start_ms = c->last_rx_ms = now;
    c->state = MV_IAX_CALLING;
    send_new(c, now);
    return c->state == MV_IAX_CALLING;
}

static void drop_acked(mv_iax_t *c, uint8_t peer_iseq) {
    for (int i = 0; i < MV_IAX_WINDOW; i++) {
        if (!c->window[i].used) continue;
        uint8_t diff = (uint8_t)(peer_iseq - c->window[i].seq);
        if (diff >= 1 && diff <= 127) c->window[i].used = 0;
    }
}

static void resend(mv_iax_t *c, mv_iax_slot_t *s, uint64_t now) {
    s->frame[2] |= 0x80; /* retransmission */
    s->frame[9] = c->iseq;
    s->sent_ms = now;
    c->retransmits++;
    transmit(c, s->frame, s->len);
}

static void on_calltoken(mv_iax_t *c, const uint8_t *ies, size_t len, uint64_t now) {
    size_t n;
    const uint8_t *v = ie_find(ies, len, IE_CALLTOKEN, &n);
    if (!v || !n || n > sizeof(c->calltoken) || ++c->calltoken_tries > 3) {
        finish(c, 1, "Call token refused");
        return;
    }
    memcpy(c->calltoken, v, n);
    c->calltoken_len = n;
    /* the call starts over */
    c->oseq = c->iseq = 0;
    c->dcall = 0;
    memset(c->window, 0, sizeof(c->window));
    send_new(c, now);
}

static void on_iax(mv_iax_t *c, int sub, uint32_t ts, const uint8_t *ies, size_t len,
                   uint64_t now) {
    size_t n;
    const uint8_t *v;
    char why[96], cause[64] = "";
    v = ie_find(ies, len, IE_CAUSE, &n);
    if (v) copy_text(cause, sizeof(cause), v, n);

    switch (sub) {
    case IAX_AUTHREQ: {
        v = ie_find(ies, len, IE_AUTHMETHODS, &n);
        int methods = n >= 2 ? be16(v) : 0;
        v = ie_find(ies, len, IE_CHALLENGE, &n);
        if (!(methods & AUTH_MD5) || !v) {
            send_bare(c, ts, IAX_ACK);
            mv_iax_hangup(c, now);
            c->failed = 1;
            snprintf(c->reason, sizeof(c->reason), "Unsupported login method");
            return;
        }
        char hex[33];
        mv_md5_hex2(v, n, c->secret, strlen(c->secret), hex);
        ies_t s = {{0}, 0, 0};
        ie_str(&s, IE_MD5_RESULT, hex);
        send_iax(c, IAX_AUTHREP, &s, now); /* also acknowledges */
        return;
    }
    case IAX_ACCEPT: {
        send_bare(c, ts, IAX_ACK);
        if (c->state == MV_IAX_CALLING) {
            c->state = MV_IAX_ACCEPTED;
            c->next_ping_ms = now + MV_IAX_PING_MS;
            c->ping_sent_ms = 0;
            uint64_t chosen = c->format;
            if ((v = ie_find(ies, len, IE_FORMAT2, &n)) && n == 9)
                chosen = ((uint64_t)be32(v + 1) << 32) | be32(v + 5);
            else if ((v = ie_find(ies, len, IE_FORMAT, &n)) && n == 4)
                chosen = be32(v);
            c->rx_format_ok = chosen == c->format;
            if (!c->rx_format_ok) {
                mv_iax_hangup(c, now);
                c->failed = 1;
                snprintf(c->reason, sizeof(c->reason), "Node chose an unsupported codec");
            }
        }
        return;
    }
    case IAX_REJECT:
        send_bare(c, ts, IAX_ACK);
        if (strstr(cause, "negotiate codec")) c->codec_refused = 1;
        snprintf(why, sizeof(why), "Rejected%s%s", cause[0] ? ": " : "", cause);
        finish(c, 1, why);
        return;
    case IAX_HANGUP: {
        send_bare(c, ts, IAX_ACK);
        /* before the link has worked, a hang-up means the node refused us */
        int refused = !mv_iax_ready(c, now);
        if (refused)
            snprintf(why, sizeof(why), "Node refused the connection%s%s",
                     cause[0] ? ": " : "", cause);
        else
            snprintf(why, sizeof(why), "Disconnected by node");
        finish(c, refused, why);
        return;
    }
    case IAX_PING:
        send_full(c, ts, FT_IAX, IAX_PONG, NULL, 0, now);
        return;
    case IAX_LAGRQ:
        send_full(c, ts, FT_IAX, IAX_LAGRP, NULL, 0, now);
        return;
    case IAX_PONG:
        send_bare(c, ts, IAX_ACK);
        if (c->ping_sent_ms && ts == c->ping_ts) {
            c->rtt_ms = (int)(now - c->ping_sent_ms);
            c->ping_sent_ms = 0;
        }
        return;
    default:
        send_bare(c, ts, IAX_ACK);
        return;
    }
}

static void on_control(mv_iax_t *c, int sub, uint64_t now) {
    switch (sub) {
    case CTL_ANSWER:
        if (c->state == MV_IAX_ACCEPTED) {
            c->state = MV_IAX_UP;
            c->answered_ms = now;
            c->next_ping_ms = now + MV_IAX_FIRST_PING_MS;
        }
        break;
    case CTL_KEY:
        c->cb.remote_key(c->cb.ctx, 1);
        break;
    case CTL_UNKEY:
        c->cb.remote_key(c->cb.ctx, 0);
        break;
    case CTL_HANGUP:
    case CTL_BUSY:
    case CTL_CONGESTION:
        mv_iax_hangup(c, now);
        c->failed = sub != CTL_HANGUP;
        snprintf(c->reason, sizeof(c->reason), "%s",
                 sub == CTL_HANGUP ? "Disconnected by node" : "Node is busy");
        break;
    default:
        break;
    }
}

static void on_full(mv_iax_t *c, const uint8_t *p, size_t len, uint64_t now) {
    uint16_t src = be16(p) & 0x7FFF, dst = be16(p + 2) & 0x7FFF;
    uint32_t ts = be32(p + 4);
    uint8_t oseq = p[8], iseq = p[9];
    int type = p[10], sub = p[11];
    const uint8_t *body = p + HEADER;
    size_t blen = len - HEADER;

    if (dst != c->scall) return;
    if (type == FT_IAX && sub == IAX_CALLTOKEN) {
        if (c->state == MV_IAX_CALLING && !c->dcall) on_calltoken(c, body, blen, now);
        return;
    }
    if (c->dcall && src != c->dcall) return;
    c->dcall = src;
    c->last_rx_ms = now;
    drop_acked(c, iseq);

    if (type == FT_IAX && sub == IAX_INVAL) {
        finish(c, 1, "Connection lost");
        return;
    }
    if (type == FT_IAX && sub == IAX_VNAK) {
        for (int i = 0; i < MV_IAX_WINDOW; i++)
            if (c->window[i].used) resend(c, &c->window[i], now);
        return;
    }
    if (type == FT_IAX && (sub == IAX_ACK || sub == IAX_TXCNT || sub == IAX_TXACC)) return;

    if (oseq != c->iseq) {
        if ((uint8_t)(c->iseq - oseq) < 128) {
            send_bare(c, ts, IAX_ACK); /* seen already: our ACK was lost */
        } else if (!c->vnak_sent) {
            c->vnak_sent = 1; /* something is missing */
            send_bare(c, ts, IAX_VNAK);
        }
        return;
    }
    c->iseq++;
    c->vnak_sent = 0;

    if (c->state == MV_IAX_CLOSING) {
        send_bare(c, ts, IAX_ACK);
        if (type == FT_IAX && sub == IAX_HANGUP) finish(c, 0, "");
        return;
    }

    if (type == FT_IAX) {
        on_iax(c, sub, ts, body, blen, now);
        return;
    }
    send_bare(c, ts, IAX_ACK);
    if (type == FT_CONTROL) {
        on_control(c, sub, now);
    } else if (type == FT_VOICE) {
        c->rx_format_ok = format_from_subclass(sub) == c->format;
        c->rx_ts = ts;
        if (c->rx_format_ok && blen && c->state >= MV_IAX_ACCEPTED)
            c->cb.voice(c->cb.ctx, ts, body, blen);
    } else if (type == FT_TEXT) {
        copy_text(c->text, sizeof(c->text), body, blen);
        if (c->text[0] == 'L' && (c->text[1] == ' ' || c->text[1] == '\0')) c->confirmed = 1;
        c->cb.text(c->cb.ctx, c->text);
    }
}

void mv_iax_input(mv_iax_t *c, const uint8_t *p, size_t len, uint64_t now) {
    if (c->state == MV_IAX_IDLE || c->state == MV_IAX_ENDED || len < 4) return;
    c->rx_packets++;
    c->rx_bytes += len;
    if (p[0] & 0x80) {
        if (len >= HEADER) on_full(c, p, len, now);
        return;
    }
    /* mini frame: source call, low 16 timestamp bits, audio */
    uint16_t src = be16(p);
    if (!src || src != c->dcall || !c->rx_format_ok || len <= 4 ||
        (c->state != MV_IAX_ACCEPTED && c->state != MV_IAX_UP))
        return;
    c->last_rx_ms = now;
    uint32_t ts = (c->rx_ts & 0xFFFF0000u) | be16(p + 2);
    int32_t step = (int32_t)(ts - c->rx_ts);
    if (step < -32768) ts += 0x10000u;
    else if (step > 32768) ts -= 0x10000u;
    c->rx_ts = ts;
    c->cb.voice(c->cb.ctx, ts, p + 4, len - 4);
}

void mv_iax_tick(mv_iax_t *c, uint64_t now) {
    if (c->state == MV_IAX_IDLE || c->state == MV_IAX_ENDED) return;

    int pending_hangup = 0;
    for (int i = 0; i < MV_IAX_WINDOW; i++) {
        mv_iax_slot_t *s = &c->window[i];
        if (!s->used) continue;
        if (c->state == MV_IAX_CLOSING && s->seq == c->hangup_seq) pending_hangup = 1;
        if (now - s->sent_ms < s->wait_ms) continue;
        if (s->tries >= MAX_TRIES) {
            finish(c, 1, c->dcall ? "Connection lost" : "No response from node");
            return;
        }
        s->tries++;
        s->wait_ms = s->wait_ms * 2 > MAX_RETRY_WAIT_MS ? MAX_RETRY_WAIT_MS : s->wait_ms * 2;
        resend(c, s, now);
    }

    if (c->state == MV_IAX_CLOSING) {
        if (!pending_hangup || now >= c->closing_ms) finish(c, 0, "");
        return;
    }
    if ((c->state == MV_IAX_CALLING || c->state == MV_IAX_ACCEPTED) &&
        now - c->start_ms > MV_IAX_SETUP_TIMEOUT_MS) {
        mv_iax_hangup(c, now);
        c->failed = 1;
        snprintf(c->reason, sizeof(c->reason), "Node did not answer");
        return;
    }
    if (c->state == MV_IAX_ACCEPTED || c->state == MV_IAX_UP) {
        if (now - c->last_rx_ms > MV_IAX_DEAD_MS) {
            finish(c, 1, "Connection lost");
            return;
        }
        if (now >= c->next_ping_ms) {
            c->next_ping_ms = now + MV_IAX_PING_MS;
            c->ping_ts = elapsed(c, now);
            c->ping_sent_ms = now;
            send_full(c, c->ping_ts, FT_IAX, IAX_PING, NULL, 0, now);
        }
    }
}

int mv_iax_ready(const mv_iax_t *c, uint64_t now) {
    if (c->state != MV_IAX_UP) return 0;
    return now - c->answered_ms >= (c->confirmed ? MV_IAX_READY_MS : MV_IAX_UNCONFIRMED_MS);
}

void mv_iax_key(mv_iax_t *c, uint64_t now) {
    if (c->state != MV_IAX_UP) return;
    c->over_active = 0;
    send_full(c, next_media_ts(c, now), FT_CONTROL, CTL_KEY, NULL, 0, now);
}

void mv_iax_voice(mv_iax_t *c, const uint8_t *data, size_t len, uint64_t now) {
    if (!mv_iax_ready(c, now) || !len || len > MV_IAX_MAX_PAYLOAD) return;
    uint32_t clock = elapsed(c, now), ts;
    if (!c->over_active) {
        ts = next_media_ts(c, now);
    } else {
        /* evenly spaced, re-anchored to the clock if the two drift apart */
        ts = c->media_ts + 20;
        if (clock > ts + 100) ts = clock;
        c->media_ts = ts;
    }
    if (!c->over_active || (ts >> 16) != c->full_voice_high) {
        c->over_active = 1;
        c->full_voice_high = ts >> 16;
        send_full(c, ts, FT_VOICE, subclass_for(c->format), data, len, now);
    } else {
        uint8_t f[4 + MV_IAX_MAX_PAYLOAD];
        put16(f, c->scall);
        put16(f + 2, (uint16_t)ts);
        memcpy(f + 4, data, len);
        transmit(c, f, 4 + len);
    }
}

void mv_iax_unkey(mv_iax_t *c, uint64_t now) {
    if (c->state != MV_IAX_UP) return;
    uint32_t ts = c->media_ts + 20;
    if (!c->over_active || elapsed(c, now) > ts + 100) ts = next_media_ts(c, now);
    else c->media_ts = ts;
    c->over_active = 0;
    send_full(c, ts, FT_CONTROL, CTL_UNKEY, NULL, 0, now);
    /* comfort noise tells the node's jitter buffer to stop filling the gap */
    send_full(c, next_media_ts(c, now), FT_CNG, 0, NULL, 0, now);
}

int mv_iax_text(mv_iax_t *c, const char *text, uint64_t now) {
    size_t n = strlen(text);
    if (!mv_iax_ready(c, now) || !n || n > MV_IAX_MAX_SEND_TEXT) return 0;
    /* leave room in the window: filling it ends the call */
    int unused = 0;
    for (int i = 0; i < MV_IAX_WINDOW; i++) unused += !c->window[i].used;
    if (unused <= MV_IAX_WINDOW / 4) return 0;
    return send_full(c, next_media_ts(c, now), FT_TEXT, 0, text, n + 1, now);
}

void mv_iax_hangup(mv_iax_t *c, uint64_t now) {
    if (c->state == MV_IAX_IDLE || c->state == MV_IAX_ENDED || c->state == MV_IAX_CLOSING) return;
    if (!c->dcall) { /* the node has not replied: nothing to tear down */
        finish(c, 0, "Disconnected");
        return;
    }
    if (c->state == MV_IAX_UP) {
        if (c->over_active) mv_iax_unkey(c, now);
        /* tells app_rpt this is deliberate */
        static const char bye[] = "!!DISCONNECT!!";
        send_full(c, next_media_ts(c, now), FT_TEXT, 0, bye, sizeof(bye), now);
    }
    ies_t s = {{0}, 0, 0};
    ie_str(&s, IE_CAUSE, "Disconnected");
    c->hangup_seq = c->oseq;
    if (c->state == MV_IAX_ENDED || !send_iax(c, IAX_HANGUP, &s, now)) return;
    c->state = MV_IAX_CLOSING;
    c->failed = 0;
    snprintf(c->reason, sizeof(c->reason), "Disconnected");
    c->closing_ms = now + CLOSING_MS;
}
