/* MD5 (RFC 1321), used only for IAX2's challenge response. */
#ifndef MV_MD5_H
#define MV_MD5_H

#include <stddef.h>

/* Lower-case hex digest of a followed by b. */
void mv_md5_hex2(const void *a, size_t a_len, const void *b, size_t b_len, char out[33]);

#endif
