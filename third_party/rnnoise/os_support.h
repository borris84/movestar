/* Written for Movestar. The RNNoise 0.2 release archive includes this header
 * from vec.h and vec_neon.h but does not ship it. These are the only names those
 * files need from it. */
#ifndef MV_RNNOISE_OS_SUPPORT_H
#define MV_RNNOISE_OS_SUPPORT_H

#include <string.h>

#define OPUS_CLEAR(dst, n) (memset((dst), 0, (n) * sizeof(*(dst))))
#define OPUS_COPY(dst, src, n) (memcpy((dst), (src), (n) * sizeof(*(dst))))

#endif
