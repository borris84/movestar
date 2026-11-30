/* Short local sounds. They are only ever mixed into the speaker output. */
#ifndef MV_CUE_H
#define MV_CUE_H

#include <stdint.h>

#define MV_CUE_RATE 44100

typedef enum {
    MV_CUE_NONE = 0,
    MV_CUE_KEY,   /* high blip */
    MV_CUE_UNKEY, /* low blip */
    MV_CUE_CLICK,
    MV_CUE_ALERT, /* three low beeps */
    MV_CUE_END_BEEP,
    MV_CUE_END_CHIRP /* two rising notes */
} mv_cue_kind_t;

typedef struct {
    mv_cue_kind_t kind;
    uint32_t pos;
    float phase, amplitude;
} mv_cue_t;

/* Length in frames. */
uint32_t mv_cue_length(mv_cue_kind_t kind);
/* level_db: peak level relative to full scale. */
void mv_cue_play(mv_cue_t *c, mv_cue_kind_t kind, int level_db);
void mv_cue_stop(mv_cue_t *c);
/* Adds the next `frames` mono samples into out. */
void mv_cue_mix(mv_cue_t *c, int frames, float *out);

#endif
