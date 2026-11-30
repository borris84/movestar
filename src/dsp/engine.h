/* The call and audio engine behind the plugin.
 *
 * An engine thread (realtime, low priority) owns the socket, the call, the
 * receive buffer and both audio chains. A job thread does the blocking work.
 * Functions marked "audio" never block and are for the audio callback. */
#ifndef MV_ENGINE_H
#define MV_ENGINE_H

#include "chain.h"
#include "codec.h"

#include <stddef.h>
#include <stdint.h>

#define MV_BLOCK_MAX 128

typedef enum {
    MV_LINK_IDLE = 0,
    MV_LINK_PREPARING, /* looking up the node, logging in */
    MV_LINK_CALLING,
    MV_LINK_ACCEPTED, /* the node is checking the login */
    MV_LINK_UP
} mv_link_t;

typedef struct {
    mv_link_t link;
    int ready;  /* connected and able to transmit */
    int rx;     /* the far end is talking */
    int failed; /* the last call ended because something went wrong */
    int codec;     /* mv_codec_id_t in use, or -1 */
    int buffer_ms; /* receive delay target */
    uint32_t event; /* increments whenever link or message changes */
    unsigned links_version;   /* changes with the node's link list */
    unsigned message_version; /* changes with the last text message */
    unsigned who_id;          /* the last finished talker query */
    int who_result;           /* mv_who_t */
    char node[16];
    char message[96];
    unsigned long tx_frames, rx_frames;
} mv_status_t;

/* Figures for the statistics screen. Bytes "sent" and "received" count codec
 * audio; "wire" adds IAX2, UDP and IPv4 headers and all other traffic. */
typedef struct {
    uint64_t audio_up, audio_down, wire_up, wire_down;
    uint64_t total_up, total_down; /* wire bytes since Movestar started */
    unsigned long packets_up, packets_down, resent;
    unsigned long frames_down;     /* audio frames received */
    unsigned late, lost, skipped;
    int rtt_ms;                    /* -1: not measured yet */
    int seconds, tx_seconds;       /* of this connection */
    int load_permille; /* share of one core the engine used, over about 2 s */
    int peak_us;       /* its longest pass in this connection */
} mv_stats_t;

typedef enum {
    MV_WHO_NONE = 0,
    MV_WHO_DONE,
    MV_WHO_TOO_SOON, /* asked again within MV_WHO_SPACING_MS: earlier answers */
    MV_WHO_NOT_CONNECTED
} mv_who_t;

/* A query for who is transmitting goes to every node linked to ours. */
#define MV_WHO_SPACING_MS 10000
#define MV_WHO_WAIT_MS 3000
#define MV_WHO_MAX 64
#define MV_LINKS_MAX 32768
#define MV_WHO_TEXT_MAX 1600
#define MV_MESSAGE_MAX 256

typedef struct mv_engine mv_engine_t;

mv_engine_t *mv_engine_create(const char *module_dir, void (*log)(const char *msg));
/* Hangs up any call and joins both threads. */
void mv_engine_destroy(mv_engine_t *e);

/* audio. The user's codecs in priority order, packed (mv_codec_list_pack).
 * Used from the next connect. */
void mv_engine_set_codecs(mv_engine_t *e, uint32_t packed);
/* audio. node is a number of 4 to 7 digits; anything else is ignored. */
void mv_engine_connect(mv_engine_t *e, const char *node);
void mv_engine_disconnect(mv_engine_t *e);
/* audio. One block of samples to transmit, and the end of a transmission
 * (why: an mv_release_t, for the log). replay: the block is received audio being
 * sent again, not the mic, so the mic processing is left out. The transmit
 * limiter applies to both. One transmission is all one or all the other. */
void mv_engine_mic(mv_engine_t *e, const int16_t *mono, int frames, int replay);
void mv_engine_mic_end(mv_engine_t *e, int why);
/* audio. The processing settings. Returns 0 if the engine has not yet taken the
 * previous ones; try again. */
int mv_engine_set_proc(mv_engine_t *e, const mv_proc_cfg_t *cfg);
/* audio. The user's own transmit audio as the node gets it, for monitoring.
 * With listen, fills mono and returns frames, or 0 while none is ready; without,
 * discards what is waiting. */
int mv_engine_sidetone(mv_engine_t *e, int16_t *mono, int frames, int listen);
/* audio. The same audio again, for recording, to be taken every block. live:
 * still transmitting. Returns how many of the frames it filled. */
int mv_engine_sent(mv_engine_t *e, int16_t *mono, int frames, int live);
/* audio. The node of the call in progress, from its answer to the hang-up, or 0;
 * rate receives the codec's sample rate, or 0. */
uint32_t mv_engine_node(const mv_engine_t *e, uint32_t *rate);
/* audio. Send a DTMF digit (0-9, *, #, A-D) to the connected node. */
void mv_engine_dtmf(mv_engine_t *e, char digit);
/* audio. Ask every linked node whether its radio is keyed; id is nonzero. */
void mv_engine_who(mv_engine_t *e, unsigned id);
/* audio. The node's link list, e.g. "T2000,R2001", and the answers to the last
 * talker query, "node,keyed,seconds;...". Both return the length, or -1 if the
 * text is changing at this moment or does not fit. */
int mv_engine_links(mv_engine_t *e, char *out, size_t cap, unsigned *version);
int mv_engine_who_answers(mv_engine_t *e, char *out, size_t cap);
/* audio. The last text message sent to us or to everyone during this call, as
 * "count|from|text"; empty if none. Returns as mv_engine_links does. */
int mv_engine_message(mv_engine_t *e, char *out, size_t cap);
/* audio */
void mv_engine_stats(mv_engine_t *e, mv_stats_t *out);
/* audio. Fills mono with received audio, padded with silence. */
void mv_engine_speaker(mv_engine_t *e, int16_t *mono, int frames);
/* audio */
int mv_engine_ready(const mv_engine_t *e);
/* audio. Nonzero from the start of a received over until it has been played. */
int mv_engine_rx_active(const mv_engine_t *e);
void mv_engine_status(mv_engine_t *e, mv_status_t *out);

#endif
