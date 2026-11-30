/* Drives the call engine with a scripted far end. The real node software is
 * exercised separately by tests/net. */
#include "check.h"
#include "iax2.h"
#include "md5.h"

typedef struct {
    uint8_t b[MV_IAX_MAX_FRAME];
    size_t n;
} pkt_t;

static pkt_t sent[4096];
static int n_sent, rd;
static uint32_t voice_ts[256];
static int n_voice, keys, unkeys;
static char last_text[MV_IAX_MAX_TEXT];
static int fuzzing;
static volatile unsigned fuzz_sum;

static void on_send(void *x, const uint8_t *d, size_t n) {
    (void)x;
    CHECK(n_sent < 4096 && n <= MV_IAX_MAX_FRAME);
    memcpy(sent[n_sent].b, d, n);
    sent[n_sent++].n = n;
}
static void on_voice(void *x, uint32_t ts, const uint8_t *d, size_t n) {
    (void)x;
    if (fuzzing) { /* read every byte offered, for the sanitiser */
        for (size_t i = 0; i < n; i++) fuzz_sum += d[i];
        return;
    }
    CHECK(n == 160 && d[0] == 0x11);
    voice_ts[n_voice++ & 255] = ts;
}
static void on_key(void *x, int k) {
    (void)x;
    if (k) keys++;
    else unkeys++;
}
static void on_text(void *x, const char *t) {
    (void)x;
    snprintf(last_text, sizeof(last_text), "%s", t);
}

static mv_iax_t c;
static uint8_t s_oseq, s_iseq; /* the fake node's counters */
static uint64_t now;

#define PEER 77
#define TOKEN "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static void start(void) {
    mv_iax_callbacks_t cb = {NULL, on_send, on_voice, on_key, on_text};
    mv_iax_init(&c, &cb);
    mv_iax_dial_t d = {"506316", "N0CALL", TOKEN, "allstar-public", "allstar", 1234, 4};
    n_sent = rd = n_voice = keys = unkeys = 0;
    s_oseq = s_iseq = 0;
    now = 1000;
    CHECK(mv_iax_dial(&c, &d, now));
}

/* next datagram from the client */
static pkt_t *take(void) {
    CHECK(rd < n_sent);
    return &sent[rd++];
}
static pkt_t *expect(int type, int sub) {
    pkt_t *p = take();
    CHECK((p->b[0] & 0x80) && p->b[10] == type && p->b[11] == sub);
    CHECK((((p->b[0] << 8) | p->b[1]) & 0x7FFF) == 1234);
    if (!(type == 6 && (sub == 4 || sub == 18))) s_iseq = (uint8_t)(p->b[8] + 1);
    return p;
}
static uint32_t ts_of(const pkt_t *p) {
    return ((uint32_t)p->b[4] << 24) | ((uint32_t)p->b[5] << 16) | ((uint32_t)p->b[6] << 8) |
           p->b[7];
}
static const uint8_t *ie(const pkt_t *p, int type, size_t *n) {
    for (size_t i = 12; i + 2 <= p->n; i += 2 + p->b[i + 1])
        if (p->b[i] == type) {
            *n = p->b[i + 1];
            return p->b + i + 2;
        }
    return NULL;
}
static void check_ie(const pkt_t *p, int type, const char *want) {
    size_t n;
    const uint8_t *v = ie(p, type, &n);
    CHECK(v && n == strlen(want) && memcmp(v, want, n) == 0);
}

/* a full frame from the node; oseq < 0 means "next in sequence" */
static void node_full(int type, int sub, uint32_t ts, const void *data, size_t len, int oseq) {
    static uint8_t f[MV_IAX_MAX_DATAGRAM];
    CHECK(len <= sizeof(f) - 12);
    int numbered = !(type == 6 && (sub == 4 || sub == 10 || sub == 18 || sub == 40));
    uint8_t o = oseq >= 0 ? (uint8_t)oseq : s_oseq;
    uint8_t h[12] = {0x80, PEER, 1234 >> 8, 1234 & 0xFF, (uint8_t)(ts >> 24), (uint8_t)(ts >> 16),
                     (uint8_t)(ts >> 8), (uint8_t)ts, o, s_iseq, (uint8_t)type, (uint8_t)sub};
    memcpy(f, h, 12);
    if (len) memcpy(f + 12, data, len);
    if (numbered && oseq < 0) s_oseq++;
    mv_iax_input(&c, f, 12 + len, now);
}
static void node_ack(void) { node_full(6, 4, 0, NULL, 0, -1); }
static void node_mini(uint16_t ts) {
    uint8_t f[164] = {0, PEER, (uint8_t)(ts >> 8), (uint8_t)ts};
    memset(f + 4, 0x11, 160);
    mv_iax_input(&c, f, sizeof(f), now);
}

static void accept_and_answer(void) {
    static const uint8_t fmt[] = {9, 4, 0, 0, 0, 4};
    expect(6, 1);
    node_full(6, 7, 5, fmt, sizeof(fmt), -1);
    expect(6, 4);
    CHECK(c.state == MV_IAX_ACCEPTED);
    node_full(4, 4, 9, NULL, 0, -1);
    expect(6, 4);
    CHECK(c.state == MV_IAX_UP);
}

/* the node's link list, which only a working link sends */
static void node_link_list(void) {
    node_full(7, 0, 12, "L ", 3, -1);
    expect(6, 4);
}

int main(void) {
    size_t n;
    /* ---- login: call token, MD5, accept, answer ---- */
    start();
    pkt_t *p = expect(6, 1);
    CHECK(p->b[12] == 11 && p->b[8] == 0 && p->b[2] == 0 && p->b[3] == 0);
    check_ie(p, 1, "s");
    check_ie(p, 2, "506316");
    check_ie(p, 4, TOKEN "/N0CALL");
    check_ie(p, 6, "allstar-public");
    CHECK(ie(p, 54, &n) && n == 0);
    const uint8_t *v = ie(p, 8, &n);
    CHECK(v && n == 4 && v[3] == 4 && v[0] == 0);

    static const uint8_t tok[] = {54, 5, 'a', 'b', 'c', 'd', 'e'};
    node_full(6, 40, 1, tok, sizeof(tok), 0);
    p = expect(6, 1);
    CHECK(p->b[8] == 0 && p->b[9] == 0);
    check_ie(p, 54, "abcde");

    static const uint8_t authreq[] = {14, 2, 0, 2, 15, 6, '9', '8', '7', '6', '5', '4'};
    node_full(6, 8, 3, authreq, sizeof(authreq), -1);
    p = expect(6, 9);
    char hex[33];
    mv_md5_hex2("987654", 6, "allstar", 7, hex);
    check_ie(p, 16, hex);
    CHECK((((p->b[2] << 8) | p->b[3]) & 0x7FFF) == PEER);

    static const uint8_t fmt[] = {9, 4, 0, 0, 0, 4};
    node_full(6, 7, 5, fmt, sizeof(fmt), -1);
    p = expect(6, 4);
    CHECK(ts_of(p) == 5 && c.state == MV_IAX_ACCEPTED);

    /* audio may arrive before the answer (the node's greeting) */
    uint8_t audio[160];
    memset(audio, 0x11, sizeof(audio));
    node_full(2, 4, 65500, audio, sizeof(audio), -1);
    expect(6, 4);
    node_mini(65520);
    node_mini(4);   /* low bits wrapped */
    node_mini(65530); /* late one from before the wrap */
    CHECK(n_voice == 4 && voice_ts[1] == 65520 && voice_ts[2] == 65540 && voice_ts[3] == 65530);

    node_full(4, 4, 9, NULL, 0, -1);
    expect(6, 4);
    CHECK(c.state == MV_IAX_UP);

    /* ---- transmit: nothing until the node can hear it ---- */
    uint8_t mic[160] = {0x22};
    mv_iax_voice(&c, mic, 160, now);
    CHECK(rd == n_sent && !mv_iax_ready(&c, now));
    CHECK(!mv_iax_ready(&c, now + MV_IAX_READY_MS)); /* answered is not enough */
    node_link_list();
    CHECK(!mv_iax_ready(&c, now + MV_IAX_READY_MS - 1));
    now += MV_IAX_READY_MS;
    CHECK(mv_iax_ready(&c, now));
    mv_iax_key(&c, now);
    p = expect(4, 12);
    uint32_t last = ts_of(p);
    mv_iax_voice(&c, mic, 160, now);
    p = expect(2, 4);
    CHECK(p->n == 172 && ts_of(p) > last);
    last = ts_of(p);
    for (int i = 0; i < 10; i++) {
        now += 20;
        mv_iax_voice(&c, mic, 160, now);
        p = take();
        CHECK(!(p->b[0] & 0x80) && p->n == 164);
        uint16_t low = (uint16_t)((p->b[2] << 8) | p->b[3]);
        CHECK(low == (uint16_t)(last + 20));
        last += 20;
    }
    mv_iax_unkey(&c, now);
    p = expect(4, 13);
    CHECK(ts_of(p) > last);
    last = ts_of(p);
    p = expect(10, 0);
    CHECK(ts_of(p) > last);
    /* the next over starts with a full frame again */
    now += 1000;
    mv_iax_voice(&c, mic, 160, now);
    expect(2, 4);
    /* a full frame whenever the high timestamp bits change */
    int fulls = 0;
    for (int i = 0; i < 3400; i++) {
        now += 20;
        n_sent = rd = 0;
        mv_iax_voice(&c, mic, 160, now);
        if (n_sent && (sent[0].b[0] & 0x80)) {
            fulls++;
            s_iseq = (uint8_t)(sent[0].b[8] + 1);
            node_ack();
        }
        node_ack();
    }
    CHECK(fulls == 1 && c.state == MV_IAX_UP);
    mv_iax_unkey(&c, now);
    n_sent = rd = 0;

    /* ---- control, text, keepalives ---- */
    node_full(4, 12, 20, NULL, 0, -1);
    node_full(4, 13, 40, NULL, 0, -1);
    CHECK(keys == 1 && unkeys == 1);
    node_full(7, 0, 50, "L T2000", 8, -1);
    CHECK(strcmp(last_text, "L T2000") == 0);
    rd = n_sent;
    node_full(6, 2, 4242, NULL, 0, -1);
    p = expect(6, 3);
    CHECK(ts_of(p) == 4242);
    node_ack();
    node_full(6, 11, 4343, NULL, 0, -1);
    p = expect(6, 12);
    CHECK(ts_of(p) == 4343);
    node_ack();

    /* a repeated frame is acknowledged but not acted on twice */
    int before = n_voice;
    node_full(2, 4, 100, audio, 160, -1);
    node_full(2, 4, 100, audio, 160, s_oseq - 1);
    CHECK(n_voice == before + 1);
    expect(6, 4);
    expect(6, 4);
    /* a gap asks for a resend, once */
    node_full(2, 4, 200, audio, 160, s_oseq + 3);
    node_full(2, 4, 220, audio, 160, s_oseq + 4);
    expect(6, 18);
    CHECK(rd == n_sent && n_voice == before + 1);

    /* ---- our unacknowledged frames are retransmitted, then given up ---- */
    mv_iax_key(&c, now);
    p = expect(4, 12);
    uint8_t seq = p->b[8];
    CHECK(!(p->b[2] & 0x80));
    now += 600;
    mv_iax_tick(&c, now);
    p = expect(4, 12);
    CHECK((p->b[2] & 0x80) && p->b[8] == seq);
    for (int i = 0; i < 30 && c.state == MV_IAX_UP; i++) {
        now += 1000;
        c.last_rx_ms = now;
        mv_iax_tick(&c, now);
    }
    CHECK(c.state == MV_IAX_ENDED && c.failed && strcmp(c.reason, "Connection lost") == 0);

    /* ---- a deliberate disconnect ---- */
    start();
    accept_and_answer();
    node_link_list();
    now += 700;
    mv_iax_voice(&c, mic, 160, now);
    expect(2, 4);
    mv_iax_hangup(&c, now);
    expect(4, 13);
    expect(10, 0);
    p = expect(7, 0);
    CHECK(p->n == 12 + 15 && memcmp(p->b + 12, "!!DISCONNECT!!", 15) == 0);
    expect(6, 5);
    CHECK(c.state == MV_IAX_CLOSING);
    node_ack();
    mv_iax_tick(&c, now);
    CHECK(c.state == MV_IAX_ENDED && !c.failed && strcmp(c.reason, "Disconnected") == 0);
    CHECK(c.secret[0] == 0 && c.calling_name[0] == 0); /* token not retained */

    /* disconnect with a silent far end still finishes */
    start();
    accept_and_answer();
    mv_iax_hangup(&c, now);
    now += 2000;
    mv_iax_tick(&c, now);
    CHECK(c.state == MV_IAX_ENDED && !c.failed);

    /* ---- text to the node ---- */
    start();
    CHECK(!mv_iax_text(&c, "D 506316 N0CALL 1 *", now)); /* not ready */
    accept_and_answer();
    node_link_list();
    CHECK(!mv_iax_text(&c, "D 506316 N0CALL 1 *", now));
    now += 700;
    CHECK(mv_iax_text(&c, "D 506316 N0CALL 1 *", now));
    p = expect(7, 0);
    CHECK(p->n == 12 + 20 && memcmp(p->b + 12, "D 506316 N0CALL 1 *", 20) == 0);
    node_ack();
    CHECK(!mv_iax_text(&c, "", now));
    char long_text[MV_IAX_MAX_SEND_TEXT + 2];
    memset(long_text, 'x', sizeof(long_text) - 1);
    long_text[sizeof(long_text) - 1] = '\0';
    CHECK(!mv_iax_text(&c, long_text, now));
    long_text[MV_IAX_MAX_SEND_TEXT] = '\0';
    CHECK(mv_iax_text(&c, long_text, now));
    expect(7, 0);
    node_ack();
    /* a flood without acknowledgements is refused, and the call survives */
    int taken = 0;
    for (int i = 0; i < 200; i++) taken += mv_iax_text(&c, "K? * N0CALL 0 0", now);
    CHECK(taken > 20 && taken < MV_IAX_WINDOW && c.state == MV_IAX_UP);

    /* ---- a hub's link list arrives whole ---- */
    start();
    accept_and_answer();
    static char hub[24000];
    strcpy(hub, "L ");
    while (strlen(hub) < 23000) {
        char entry[16];
        snprintf(entry, sizeof(entry), "T%u,", 2000 + (unsigned)strlen(hub) / 6);
        strcat(hub, entry);
    }
    strcat(hub, "R999999");
    node_full(7, 0, 12, hub, strlen(hub) + 1, -1);
    CHECK(strcmp(last_text, hub) == 0 && c.confirmed);

    /* ---- round trip time, from our pings ---- */
    start();
    accept_and_answer();
    node_link_list();
    CHECK(c.rtt_ms == -1);
    now += MV_IAX_FIRST_PING_MS - 1;
    mv_iax_tick(&c, now);
    CHECK(rd == n_sent);
    now += 1;
    mv_iax_tick(&c, now);
    p = expect(6, 2);
    uint32_t ping_ts = ts_of(p);
    now += 85;
    node_full(6, 3, ping_ts + 1, NULL, 0, -1); /* not an answer to ours */
    CHECK(c.rtt_ms == -1);
    node_full(6, 3, ping_ts, NULL, 0, -1);
    CHECK(c.rtt_ms == 85);
    now += MV_IAX_PING_MS;
    rd = n_sent;
    mv_iax_tick(&c, now);
    p = expect(6, 2);
    now += 40;
    node_full(6, 3, ts_of(p), NULL, 0, -1);
    CHECK(c.rtt_ms == 40);

    /* ---- the ways a call fails ---- */
    start();
    for (int i = 0; i < 40 && c.state != MV_IAX_ENDED; i++) {
        now += 500;
        mv_iax_tick(&c, now);
    }
    CHECK(c.failed && strcmp(c.reason, "No response from node") == 0);
    CHECK(c.retransmits >= 4);

    start();
    expect(6, 1);
    static const uint8_t cause[] = {22, 7, 'N', 'o', ' ', 'a', 'u', 't', 'h'};
    node_full(6, 6, 1, cause, sizeof(cause), -1);
    CHECK(c.state == MV_IAX_ENDED && strcmp(c.reason, "Rejected: No auth") == 0);

    start(); /* the dialplan hangs up when the token is bad */
    expect(6, 1);
    node_full(6, 7, 5, NULL, 0, -1);
    node_full(6, 5, 6, NULL, 0, -1);
    CHECK(c.failed && strcmp(c.reason, "Node refused the connection") == 0);

    start();
    accept_and_answer();
    node_link_list();
    now += MV_IAX_READY_MS;
    node_full(6, 5, 6, NULL, 0, -1);
    CHECK(c.state == MV_IAX_ENDED && !c.failed && strcmp(c.reason, "Disconnected by node") == 0);

    /* as seen from a real node with a bad token: answer, wait a second, hang up */
    start();
    accept_and_answer();
    now += 1000;
    CHECK(!mv_iax_ready(&c, now));
    node_full(6, 5, 6, NULL, 0, -1);
    CHECK(c.failed && strcmp(c.reason, "Node refused the connection") == 0);

    /* a node that never sends a link list is still usable after a pause */
    start();
    accept_and_answer();
    CHECK(!mv_iax_ready(&c, now + MV_IAX_UNCONFIRMED_MS - 1));
    CHECK(mv_iax_ready(&c, now + MV_IAX_UNCONFIRMED_MS));

    start();
    expect(6, 1);
    node_full(6, 7, 5, NULL, 0, -1);
    c.window[0].used = 0;
    for (int i = 0; i < 40 && c.state == MV_IAX_ACCEPTED; i++) {
        now += 1000;
        c.last_rx_ms = now;
        memset(c.window, 0, sizeof(c.window));
        mv_iax_tick(&c, now);
    }
    CHECK(strcmp(c.reason, "Node did not answer") == 0);

    start();
    accept_and_answer();
    now += MV_IAX_DEAD_MS + 1;
    mv_iax_tick(&c, now);
    CHECK(c.failed && strcmp(c.reason, "Connection lost") == 0);

    start(); /* a codec we did not offer */
    expect(6, 1);
    static const uint8_t gsm[] = {9, 4, 0, 0, 0, 2};
    node_full(6, 7, 5, gsm, sizeof(gsm), -1);
    CHECK(c.failed && strstr(c.reason, "codec"));

    /* ---- codecs ---- */
    static const struct {
        uint64_t format;
        uint8_t sub;
        size_t len;
    } codecs[] = {{1u << 15, 0x80 | 15, 640}, {1u << 12, 0x80 | 12, 160},
                  {1ull << 34, 0x80 | 34, 77}, {1u << 5, 1u << 5, 80}, {2, 2, 33}};
    for (size_t k = 0; k < sizeof(codecs) / sizeof(codecs[0]); k++) {
        mv_iax_callbacks_t cb = {NULL, on_send, on_voice, on_key, on_text};
        mv_iax_init(&c, &cb);
        uint64_t f = codecs[k].format;
        mv_iax_dial_t d = {"506316", "N0CALL", TOKEN, "allstar-public", "allstar", 1234, f};
        n_sent = rd = n_voice = 0;
        s_oseq = s_iseq = 0;
        CHECK(mv_iax_dial(&c, &d, now));
        p = expect(6, 1);
        v = ie(p, 55, &n); /* 64-bit capability */
        CHECK(v && n == 9 && v[0] == 0);
        uint64_t got = 0;
        for (int i = 1; i < 9; i++) got = got << 8 | v[i];
        CHECK(got == f);
        v = ie(p, 9, &n);
        CHECK(v && n == 4 && (uint32_t)((v[0] << 24) | (v[1] << 16) | (v[2] << 8) | v[3]) ==
                                 (uint32_t)f);
        uint8_t fmt2[11] = {56, 9, 0};
        for (int i = 0; i < 8; i++) fmt2[3 + i] = (uint8_t)(f >> (56 - 8 * i));
        node_full(6, 7, 5, fmt2, sizeof(fmt2), -1);
        expect(6, 4);
        CHECK(c.state == MV_IAX_ACCEPTED);
        node_full(4, 4, 9, NULL, 0, -1);
        expect(6, 4);
        node_link_list();
        now += MV_IAX_READY_MS;
        uint8_t payload[640];
        memset(payload, 0x11, sizeof(payload));
        mv_iax_voice(&c, payload, codecs[k].len, now);
        p = expect(2, codecs[k].sub);
        CHECK(p->n == 12 + codecs[k].len);
        now += 20;
        mv_iax_voice(&c, payload, codecs[k].len, now);
        p = take();
        CHECK(p->n == 4 + codecs[k].len);
        /* voice in another codec is acknowledged and dropped */
        fuzzing = 1;
        unsigned before_sum = fuzz_sum;
        node_full(2, codecs[k].sub == 4 ? 2 : 4, 100, payload, 160, -1);
        CHECK(fuzz_sum == before_sum);
        node_full(2, codecs[k].sub, 120, payload, codecs[k].len, -1);
        CHECK(fuzz_sum == before_sum + 0x11 * codecs[k].len);
        fuzzing = 0;
    }
    /* a refused codec is reported so that the next can be tried */
    start();
    expect(6, 1);
    static const uint8_t nocodec[] = {22, 25, 'U', 'n', 'a', 'b', 'l', 'e', ' ', 't', 'o', ' ',
                                      'n', 'e', 'g', 'o', 't', 'i', 'a', 't', 'e', ' ', 'c',
                                      'o', 'd', 'e', 'c'};
    node_full(6, 6, 1, nocodec, sizeof(nocodec), -1);
    CHECK(c.state == MV_IAX_ENDED && c.codec_refused);
    start();
    expect(6, 1);
    node_full(6, 6, 1, cause, sizeof(cause), -1);
    CHECK(!c.codec_refused);
    /* two codecs at once, or none, are not a valid offer */
    mv_iax_dial_t two = {"506316", "N0CALL", TOKEN, "allstar-public", "allstar", 1, 6};
    CHECK(!mv_iax_dial(&c, &two, now));
    two.format = 0;
    CHECK(!mv_iax_dial(&c, &two, now));

    /* frames for another call are ignored */
    start();
    uint8_t other[12] = {0x80, PEER, 0, 9, 0, 0, 0, 0, 0, 1, 6, 6};
    mv_iax_input(&c, other, sizeof(other), now);
    CHECK(c.state == MV_IAX_CALLING);

    /* ---- hostile input must not crash or overrun (ASan/UBSan) ---- */
    uint32_t seed = 7;
    fuzzing = 1;
    for (int round = 0; round < 200000; round++) {
        if (c.state == MV_IAX_ENDED || round % 97 == 0) start();
        uint8_t junk[900];
        seed = seed * 1103515245u + 12345u;
        size_t len = (seed >> 8) % sizeof(junk);
        for (size_t i = 0; i < len; i++) {
            seed = seed * 1103515245u + 12345u;
            junk[i] = (uint8_t)(seed >> 16);
        }
        if (len > 12 && (seed & 3)) { /* often look like it is for this call */
            junk[0] = 0x80, junk[1] = PEER, junk[2] = 1234 >> 8, junk[3] = 1234 & 0xFF;
            junk[8] = c.iseq;
            junk[10] = (uint8_t)"\x02\x04\x06\x06\x07\x06\x0a\x06"[(seed >> 5) & 7];
            junk[11] = (uint8_t)((seed >> 9) % 45);
        }
        uint8_t *exact = malloc(len ? len : 1);
        memcpy(exact, junk, len);
        mv_iax_input(&c, exact, len, now);
        free(exact);
        n_sent = rd = 0;
        now += 3;
        mv_iax_tick(&c, now);
        n_sent = rd = 0;
    }
    puts("ok");
    return 0;
}
