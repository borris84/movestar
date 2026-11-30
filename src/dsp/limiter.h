/* Look-ahead brick-wall limiter. The output magnitude never exceeds the ceiling,
 * for any input. There is deliberately no bypass or setting. */
#ifndef MV_LIMITER_H
#define MV_LIMITER_H

#include <stddef.h>

#define MV_LIMITER_MAX_LOOKAHEAD 96 /* samples: 2 ms at 48 kHz */

typedef struct {
    float ceiling, release;
    float delay[MV_LIMITER_MAX_LOOKAHEAD + 1];
    float need[MV_LIMITER_MAX_LOOKAHEAD + 1]; /* gain each recent sample requires */
    float held[MV_LIMITER_MAX_LOOKAHEAD + 1]; /* windowed minimum, with release */
    float previous;
    int pos;
    int lookahead; /* samples: 2 ms */
} mv_limiter_t;

void mv_limiter_init(mv_limiter_t *l, float ceiling, int sample_rate);
void mv_limiter_reset(mv_limiter_t *l);
/* Output is delayed by l->lookahead samples. in and out may alias. */
void mv_limiter_process(mv_limiter_t *l, const float *in, float *out, size_t n);

#endif
