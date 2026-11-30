/* The six codecs Movestar can use with a node, behind one interface: 20 ms of
 * 16-bit audio at the codec's rate in or out. */
#ifndef MV_CODEC_H
#define MV_CODEC_H

#include <stddef.h>
#include <stdint.h>

/* The order here is the default priority. */
typedef enum {
    MV_CODEC_SLIN16 = 0,
    MV_CODEC_G722,
    MV_CODEC_OPUS,
    MV_CODEC_ULAW,
    MV_CODEC_ADPCM,
    MV_CODEC_GSM,
    MV_CODEC_COUNT
} mv_codec_id_t;

#define MV_CODEC_MAX_FRAME 960    /* samples: 20 ms at 48 kHz */
#define MV_CODEC_MAX_PAYLOAD 1280 /* bytes */

typedef struct {
    const char *key;   /* "slin16": used in settings */
    const char *label; /* "SLIN16": shown and spoken */
    uint64_t iax_format;
    int rate;
    int frame; /* samples per 20 ms */
    /* Lossy codecs rebuild peaks above what went in, so the transmit limiter
     * sits this far below -5 dBFS. That keeps speech decoded at the far end
     * under -5 dBFS nearly always; it is not a guarantee there, because rare
     * transients (GSM and Opus most) can exceed any reasonable margin. What
     * enters the encoder is strictly limited. */
    float headroom_db;
} mv_codec_info_t;

const mv_codec_info_t *mv_codec_info(mv_codec_id_t id);
/* -1 if unknown. */
int mv_codec_by_key(const char *key, size_t len);

/* An ordered list of enabled codecs. */
typedef struct {
    int count;
    uint8_t id[MV_CODEC_COUNT];
} mv_codec_list_t;

/* Parse "g722,ulaw"; unknown names and repeats are ignored. */
mv_codec_list_t mv_codec_list_parse(const char *text);
/* The codecs on to begin with, in priority order. SLIN16, G.722 and Opus start
 * off: few nodes take them. */
mv_codec_list_t mv_codec_list_default(void);
/* Pack into one word, for handing between threads, and back. */
uint32_t mv_codec_list_pack(const mv_codec_list_t *l);
mv_codec_list_t mv_codec_list_unpack(uint32_t packed);

typedef struct mv_codec mv_codec_t;

/* Allocates; call off the audio and engine threads, or ahead of time. */
mv_codec_t *mv_codec_create(mv_codec_id_t id);
void mv_codec_destroy(mv_codec_t *c);
/* Forget history, at the start of a call. */
void mv_codec_reset(mv_codec_t *c);
/* Encode exactly one frame. Returns the payload length, or 0 on failure. */
size_t mv_codec_encode(mv_codec_t *c, const int16_t *pcm, uint8_t *out, size_t cap);
/* Decode a received payload (one or more frames). Returns samples written. */
size_t mv_codec_decode(mv_codec_t *c, const uint8_t *data, size_t len, int16_t *pcm,
                       size_t cap);
/* How long a received payload lasts, in milliseconds; 0 if it makes no sense. */
int mv_codec_duration_ms(mv_codec_id_t id, const uint8_t *data, size_t len);
/* Fill in for one lost frame. Returns samples written (one frame). */
size_t mv_codec_conceal(mv_codec_t *c, int16_t *pcm, size_t cap);

#endif
