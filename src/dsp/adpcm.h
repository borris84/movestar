/* Dialogic (OKI) 4-bit ADPCM, which Asterisk calls "adpcm". Two samples per
 * byte, first sample in the high nibble. */
#ifndef MV_ADPCM_H
#define MV_ADPCM_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int signal; /* 12-bit predictor */
    int index;  /* into the step table */
} mv_adpcm_t;

void mv_adpcm_reset(mv_adpcm_t *s);
/* samples must be even; writes samples / 2 bytes. */
void mv_adpcm_encode(mv_adpcm_t *s, const int16_t *in, size_t samples, uint8_t *out);
/* writes bytes * 2 samples. */
void mv_adpcm_decode(mv_adpcm_t *s, const uint8_t *in, size_t bytes, int16_t *out);

#endif
