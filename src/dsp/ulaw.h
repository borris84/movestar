/* G.711 mu-law. */
#ifndef MV_ULAW_H
#define MV_ULAW_H

#include <stdint.h>

#define MV_ULAW_SILENCE 0xFF

uint8_t mv_ulaw_encode(int16_t sample);
int16_t mv_ulaw_decode(uint8_t code);

/* The largest decoded level that does not exceed `ceiling`. A signal clamped to
 * this level can never decode above `ceiling` at the far end. */
int16_t mv_ulaw_level_at_or_below(double ceiling);

#endif
