/* One outgoing IAX2 call (RFC 5456) to an AllStarLink node, with app login
 * (ASL002). One codec is offered per call: the node chooses by its own list, so
 * the owner tries codecs in the user's order and moves on if one is refused.
 *
 * No sockets, threads or clocks: the owner feeds in datagrams and the time, and
 * receives datagrams to send through a callback. See
 * AllStarLink/asl-client-examples for the node's side of the conversation. */
#ifndef MV_IAX2_H
#define MV_IAX2_H

#include <stddef.h>
#include <stdint.h>

#define MV_IAX_MAX_PAYLOAD 1280
#define MV_IAX_MAX_FRAME (MV_IAX_MAX_PAYLOAD + 12)
#define MV_IAX_WINDOW 64
/* A big hub's link list runs to many kilobytes in one frame. */
#define MV_IAX_MAX_TEXT 32768
#define MV_IAX_MAX_DATAGRAM (MV_IAX_MAX_TEXT + 12)
#define MV_IAX_MAX_SEND_TEXT 255

/* Answering does not mean the link works: a node that rejects the login also
 * answers, then hangs up about a second later. A working link soon sends its
 * link list. It also ignores audio for 500 ms after answering. */
#define MV_IAX_READY_MS 600        /* with the link list received */
#define MV_IAX_UNCONFIRMED_MS 2500 /* without it */
#define MV_IAX_SETUP_TIMEOUT_MS 30000
#define MV_IAX_DEAD_MS 40000
#define MV_IAX_PING_MS 20000
#define MV_IAX_FIRST_PING_MS 2000 /* after answering: an early round trip time */

typedef enum {
    MV_IAX_IDLE = 0,
    MV_IAX_CALLING,  /* NEW sent */
    MV_IAX_ACCEPTED, /* logged in at the IAX level; the node is checking us */
    MV_IAX_UP,       /* answered */
    MV_IAX_CLOSING,  /* HANGUP sent */
    MV_IAX_ENDED
} mv_iax_state_t;

typedef struct {
    void *ctx;
    void (*send)(void *ctx, const uint8_t *data, size_t len);
    void (*voice)(void *ctx, uint32_t ts, const uint8_t *data, size_t len);
    void (*remote_key)(void *ctx, int keyed);
    void (*text)(void *ctx, const char *text);
} mv_iax_callbacks_t;

typedef struct {
    const char *node;     /* target node number */
    const char *callsign; /* upper case */
    const char *token;    /* one-time token from App Authentication */
    const char *username; /* "allstar-public" */
    const char *secret;   /* "allstar" */
    uint16_t source_call; /* 1..32767, random */
    uint64_t format;      /* the one codec offered: an AST_FORMAT_* bit */
} mv_iax_dial_t;

typedef struct {
    int used;
    uint8_t seq;
    size_t len;
    uint8_t frame[MV_IAX_MAX_FRAME];
    uint64_t sent_ms;
    uint32_t wait_ms;
    int tries;
} mv_iax_slot_t;

typedef struct {
    mv_iax_callbacks_t cb;
    mv_iax_state_t state;
    char reason[96]; /* why the call ended */
    int failed;      /* ended for a reason other than a normal disconnect */
    int confirmed;   /* the node has sent its link list */
    int codec_refused; /* the node would not take the codec offered */
    uint64_t format;

    uint16_t scall, dcall;
    uint8_t oseq, iseq;
    int vnak_sent;
    uint64_t start_ms, last_rx_ms, answered_ms, next_ping_ms, closing_ms;
    uint8_t hangup_seq;

    char node[16], callsign[16], username[32], secret[64];
    char calling_name[96];
    uint8_t calltoken[255];
    size_t calltoken_len;
    int calltoken_tries;

    mv_iax_slot_t window[MV_IAX_WINDOW];

    uint32_t media_ts; /* last timestamp used by a voice, control or text frame */
    int over_active;
    uint32_t full_voice_high;

    int rx_format_ok;
    uint32_t rx_ts;

    unsigned long tx_packets, rx_packets, tx_bytes, rx_bytes, retransmits;
    uint32_t ping_ts;
    uint64_t ping_sent_ms; /* 0: no ping waiting for its answer */
    int rtt_ms;            /* -1 until measured */
    char text[MV_IAX_MAX_TEXT]; /* the text frame being delivered */
} mv_iax_t;

void mv_iax_init(mv_iax_t *c, const mv_iax_callbacks_t *cb);
/* Returns 0 if the arguments do not fit. */
int mv_iax_dial(mv_iax_t *c, const mv_iax_dial_t *d, uint64_t now_ms);
void mv_iax_input(mv_iax_t *c, const uint8_t *data, size_t len, uint64_t now_ms);
void mv_iax_tick(mv_iax_t *c, uint64_t now_ms);

/* The link works and the node can hear us. */
int mv_iax_ready(const mv_iax_t *c, uint64_t now_ms);

/* Transmitting: key, then one 20 ms frame at a time without gaps (the node keys
 * on voice), then unkey. */
void mv_iax_key(mv_iax_t *c, uint64_t now_ms);
void mv_iax_voice(mv_iax_t *c, const uint8_t *data, size_t len, uint64_t now_ms);
void mv_iax_unkey(mv_iax_t *c, uint64_t now_ms);

/* Send a text frame to the node. Returns 0 if the link is not ready, the text is
 * too long, or too much is still unacknowledged. */
int mv_iax_text(mv_iax_t *c, const char *text, uint64_t now_ms);

void mv_iax_hangup(mv_iax_t *c, uint64_t now_ms);

#endif
