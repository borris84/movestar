/* The call and audio engine behind the plugin.
 *
 * An engine thread (realtime, low priority) owns the socket, the call, the
 * receive buffer and both audio chains. A job thread does the blocking work.
 * Functions marked "audio" never block and are for the audio callback. */
#ifndef MV_ENGINE_H
#define MV_ENGINE_H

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
    char node[16];
    char message[96];
    unsigned long tx_frames, rx_frames;
} mv_status_t;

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
/* audio. One block of mic samples to transmit, and the end of a transmission
 * (why: an mv_release_t, for the log). */
void mv_engine_mic(mv_engine_t *e, const int16_t *mono, int frames);
void mv_engine_mic_end(mv_engine_t *e, int why);
/* audio. Fills mono with received audio, padded with silence. */
void mv_engine_speaker(mv_engine_t *e, int16_t *mono, int frames);
/* audio */
int mv_engine_ready(const mv_engine_t *e);
/* audio. Nonzero from the start of a received over until it has been played. */
int mv_engine_rx_active(const mv_engine_t *e);
void mv_engine_status(mv_engine_t *e, mv_status_t *out);

#endif
