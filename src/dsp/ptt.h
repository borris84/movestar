/* Push-to-talk sequencing, run once per audio block.
 *
 *   key down -> tone -> guard -> transmit (mic captured) -> key up -> tone
 *
 * The mic is captured only in the transmit state, so the local tones can never
 * reach the network even when the speaker feeds the mic. */
#ifndef MV_PTT_H
#define MV_PTT_H

#include "cue.h"

#include <stdint.h>

#define MV_PTT_RATE MV_CUE_RATE
#define MV_PTT_ALERT_DB (-20)
#define MV_PTT_GUARD_FRAMES (MV_PTT_RATE * 30 / 1000)
#define MV_PTT_TIMEOUT_FRAMES (MV_PTT_RATE * 180u) /* app_rpt's default totime */

typedef enum { MV_PTT_IDLE = 0, MV_PTT_TONE, MV_PTT_GUARD, MV_PTT_TX } mv_ptt_state_t;

/* Why transmitting was ended, or refused, by something other than the user. */
typedef enum {
    MV_RELEASE_NONE = 0,
    MV_RELEASE_NOT_CONNECTED,
    MV_RELEASE_BACKGROUND,
    MV_RELEASE_UI_STALLED,
    MV_RELEASE_TIMEOUT
} mv_release_t;

/* The sound at key down and key up. The forced-release alert always plays. */
typedef enum { MV_KEY_BLIP = 0, MV_KEY_CLICK, MV_KEY_SILENT, MV_KEY_STYLES } mv_key_style_t;

typedef struct {
    mv_ptt_state_t state;
    uint32_t active_id, blocked_id;
    uint32_t pos, tx_frames, timeout_frames;
    uint32_t release_seq;
    mv_release_t release_reason;
    mv_cue_t cue;
    mv_key_style_t style;
    int level_db;
} mv_ptt_t;

typedef struct {
    int capture; /* send this block's mic audio */
    int end;     /* the transmission ended: nothing more follows */
} mv_ptt_out_t;

void mv_ptt_init(mv_ptt_t *p);

/* key_id: 0 = not keyed; each new key press carries a new non-zero value. After
 * a forced release the same value never keys again, so a repeated report of an
 * old press cannot restart transmitting.
 * hold: a reason transmitting is not allowed right now, or MV_RELEASE_NONE.
 * tone: receives `frames` mono samples of local tone to mix into the output. */
mv_ptt_out_t mv_ptt_block(mv_ptt_t *p, uint32_t key_id, mv_release_t hold, int frames,
                          float *tone);

#endif
