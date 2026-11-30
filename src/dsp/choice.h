/* Which codec to offer a node next. A node's refusals are remembered for a day,
 * so that later calls go straight to a codec it accepts. File I/O: job thread. */
#ifndef MV_CHOICE_H
#define MV_CHOICE_H

#include "codec.h"

#include <stdint.h>

#define MV_REFUSAL_SECONDS 86400

/* The first codec in the user's list that has not been refused in this attempt
 * (`refused` is a bit per codec id) nor remembered as refused. If memory rules
 * out everything left, memory is ignored: the node may have changed. -1 if this
 * attempt has exhausted the list. */
int mv_choose_codec(const mv_codec_list_t *wanted, uint32_t refused, uint32_t remembered);

/* Codecs this node refused within the last day. `path` is the memory file. */
uint32_t mv_refusals_load(const char *path, const char *node, int64_t now);
void mv_refusals_add(const char *path, const char *node, mv_codec_id_t id, int64_t now);
/* The node accepted this codec: forget any refusal of it. */
void mv_refusals_clear(const char *path, const char *node, mv_codec_id_t id, int64_t now);

#endif
