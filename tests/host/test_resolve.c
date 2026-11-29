/* Parses hand-built DNS replies. The live query is only tried on the device. */
#include "check.h"
#include "resolve.h"

#include <stdint.h>

static uint8_t msg[512];
static size_t len;

static void u8(unsigned v) { msg[len++] = (uint8_t)v; }
static void u16(unsigned v) { u8(v >> 8); u8(v & 0xFF); }
static void name(const char *dotted) {
    const char *p = dotted;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t n = dot ? (size_t)(dot - p) : strlen(p);
        u8((unsigned)n);
        memcpy(msg + len, p, n);
        len += n;
        p += n + (dot ? 1 : 0);
    }
    u8(0);
}
static void header(unsigned answers) {
    len = 0;
    u16(0x1234); u16(0x8180); u16(1); u16(answers); u16(0); u16(0);
    name("_iax._udp.2002.nodes.allstarlink.org"); u16(33); u16(1);
}
/* answer owned by the question name, via a compression pointer */
static size_t record(unsigned type) {
    u16(0xC00C); u16(type); u16(1); u16(0); u16(60);
    size_t at = len;
    u16(0);
    return at;
}
static void end_record(size_t at) {
    size_t n = len - at - 2;
    msg[at] = (uint8_t)(n >> 8);
    msg[at + 1] = (uint8_t)n;
}
static void srv(unsigned prio, unsigned weight, unsigned port, const char *target) {
    size_t at = record(33);
    u16(prio); u16(weight); u16(port); name(target);
    end_record(at);
}

int main(void) {
    mv_srv_t s;
    char ip[16];

    CHECK(mv_node_number_valid("2002") && mv_node_number_valid("506317"));
    CHECK(!mv_node_number_valid("200") && !mv_node_number_valid("12345678"));
    CHECK(!mv_node_number_valid("20a2") && !mv_node_number_valid("20.2"));

    header(1);
    srv(10, 10, 4569, "2002.nodes.allstarlink.org");
    CHECK(mv_dns_parse_srv(msg, len, &s));
    CHECK(s.port == 4569 && strcmp(s.target, "2002.nodes.allstarlink.org") == 0);

    header(3);
    srv(20, 90, 1, "c.example.org");
    srv(10, 5, 2, "b.example.org");
    srv(10, 50, 3, "a.example.org");
    CHECK(mv_dns_parse_srv(msg, len, &s) && s.port == 3);

    /* every truncation is rejected or parses cleanly, never read out of bounds */
    size_t full = len;
    for (size_t n = 0; n < full; n++) {
        uint8_t *copy = malloc(n ? n : 1);
        memcpy(copy, msg, n);
        CHECK(!mv_dns_parse_srv(copy, n, &s));
        free(copy);
    }

    /* compression loop */
    header(1);
    size_t at = record(33);
    u16(1); u16(1); u16(4569);
    size_t here = len;
    u16(0xC000 | (unsigned)here);
    end_record(at);
    CHECK(!mv_dns_parse_srv(msg, len, &s));

    /* error reply, and a name with a character we will not pass on */
    header(1);
    srv(1, 1, 4569, "a.example.org");
    msg[3] = 0x83;
    CHECK(!mv_dns_parse_srv(msg, len, &s));
    header(1);
    srv(1, 1, 4569, "bad;name.org");
    CHECK(!mv_dns_parse_srv(msg, len, &s));
    header(0);
    CHECK(!mv_dns_parse_srv(msg, len, &s));

    /* A reply with a CNAME ahead of the address */
    header(2);
    at = record(5); name("alias.example.org"); end_record(at);
    at = record(1); u8(18); u8(224); u8(69); u8(177); end_record(at);
    CHECK(mv_dns_parse_a(msg, len, ip) && strcmp(ip, "18.224.69.177") == 0);
    CHECK(!mv_dns_parse_srv(msg, len, &s));

    mv_endpoint_t ep;
    char err[64];
    CHECK(!mv_resolve_node("../x", &ep, err, sizeof(err)));
    CHECK(strcmp(err, "Bad node number") == 0);

    puts("ok");
    return 0;
}
