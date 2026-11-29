/* AllStarLink node lookup: SRV _iax._udp.<node>.nodes.allstarlink.org, then the
 * target's A record. Blocking; never call from the audio callback. */
#ifndef MV_RESOLVE_H
#define MV_RESOLVE_H

#include <stddef.h>
#include <stdint.h>

#define MV_DNS_NAME_MAX 254

typedef struct {
    char target[MV_DNS_NAME_MAX];
    char address[16]; /* dotted IPv4 */
    uint16_t port;
} mv_endpoint_t;

typedef struct {
    uint16_t priority, weight, port;
    char target[MV_DNS_NAME_MAX];
} mv_srv_t;

int mv_node_number_valid(const char *node);

/* Parse a DNS response. Each returns 1 if a usable record was found. For SRV
 * the lowest priority wins, then the highest weight. */
int mv_dns_parse_srv(const uint8_t *msg, size_t len, mv_srv_t *out);
int mv_dns_parse_a(const uint8_t *msg, size_t len, char out[16]);

/* Returns 1 on success; otherwise 0 with a short reason in err. */
int mv_resolve_node(const char *node, mv_endpoint_t *out, char *err, size_t err_cap);

#endif
