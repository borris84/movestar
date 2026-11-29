/* Rational-ratio polyphase resampler with a Kaiser-windowed sinc low-pass:
 * flat to pass_hz, at least 80 dB down from stop_hz upwards. */
#ifndef MV_RESAMPLE_H
#define MV_RESAMPLE_H

#include <stddef.h>

typedef struct mv_resampler mv_resampler_t;

/* Allocates; call off the audio thread. */
mv_resampler_t *mv_resampler_create(int in_rate, int out_rate, double pass_hz, double stop_hz);
void mv_resampler_destroy(mv_resampler_t *r);
void mv_resampler_reset(mv_resampler_t *r);

/* Consume all n input samples. Returns the number of outputs written; out must
 * have room for n * out_rate / in_rate + 2. */
size_t mv_resampler_process(mv_resampler_t *r, const float *in, size_t n, float *out);

/* Input samples needed to push everything already consumed through the filter. */
size_t mv_resampler_tail(const mv_resampler_t *r);

#endif
