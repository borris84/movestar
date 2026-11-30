#include "secret.h"
#include "appauth.h" /* mv_wipe */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NONCE 16
#define BODY (2 + MV_SECRET_MAX)
#define TAG 32
#define RAW (NONCE + BODY + TAG)
/* makes each guess at the hardware numbers cost something */
#define STRETCH 50000

static const char *serial_file = NULL, *card_file = NULL;

/* ---- SHA-256 (FIPS 180-4) and HMAC (RFC 2104) ----------------------------- */

typedef struct {
    uint32_t h[8];
    uint8_t block[64];
    size_t used;
    uint64_t total;
} sha_t;

static uint32_t ror(uint32_t v, int n) { return v >> n | v << (32 - n); }

static void sha_block(sha_t *s, const uint8_t *p) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
        0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
        0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
        0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
        0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
        0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2};
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
               (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t a = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3;
        uint32_t b = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10;
        w[i] = w[i - 16] + a + w[i - 7] + b;
    }
    memcpy(v, s->h, sizeof(v));
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) +
                      ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
        uint32_t t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) +
                      ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof(v[0]));
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) s->h[i] += v[i];
    mv_wipe(w, sizeof(w));
    mv_wipe(v, sizeof(v));
}

static void sha_start(sha_t *s) {
    static const uint32_t H[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                  0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, H, sizeof(H));
    s->used = 0;
    s->total = 0;
}

static void sha_add(sha_t *s, const void *data, size_t len) {
    const uint8_t *p = data;
    s->total += len;
    while (len) {
        size_t n = 64 - s->used < len ? 64 - s->used : len;
        memcpy(s->block + s->used, p, n);
        s->used += n;
        p += n;
        len -= n;
        if (s->used == 64) {
            sha_block(s, s->block);
            s->used = 0;
        }
    }
}

static void sha_end(sha_t *s, uint8_t out[32]) {
    uint64_t bits = s->total * 8;
    uint8_t pad = 0x80, zero = 0, length[8];
    sha_add(s, &pad, 1);
    while (s->used != 56) sha_add(s, &zero, 1);
    for (int i = 0; i < 8; i++) length[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha_add(s, length, 8);
    for (int i = 0; i < 32; i++) out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
    mv_wipe(s, sizeof(*s));
}

void mv_sha256(const void *data, size_t len, uint8_t out[32]) {
    sha_t s;
    sha_start(&s);
    sha_add(&s, data, len);
    sha_end(&s, out);
}

void mv_hmac_sha256(const void *key, size_t key_len, const void *data, size_t len,
                    uint8_t out[32]) {
    uint8_t k[64] = {0}, pad[64], inner[32];
    if (key_len > 64) mv_sha256(key, key_len, k);
    else memcpy(k, key, key_len);
    sha_t s;
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha_start(&s);
    sha_add(&s, pad, 64);
    sha_add(&s, data, len);
    sha_end(&s, inner);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha_start(&s);
    sha_add(&s, pad, 64);
    sha_add(&s, inner, 32);
    sha_end(&s, out);
    mv_wipe(k, sizeof(k));
    mv_wipe(pad, sizeof(pad));
    mv_wipe(inner, sizeof(inner));
}

/* ---- the device's key ----------------------------------------------------- */

void mv_secret_device_files(const char *serial, const char *card) {
    serial_file = serial;
    card_file = card;
}

/* A hardware number, without the NUL or newline it ends in. Returns its length. */
static size_t read_number(const char *path, char *out, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n;
    do n = read(fd, out, cap);
    while (n < 0 && errno == EINTR);
    close(fd);
    while (n > 0 && (out[n - 1] == '\0' || out[n - 1] == '\n')) n--;
    return n >= 8 ? (size_t)n : 0;
}

/* Two keys, to encrypt with and to authenticate with. */
static int device_keys(uint8_t encrypt[32], uint8_t authenticate[32]) {
    char serial[128], card[128], both[300];
    size_t a = read_number(serial_file ? serial_file
                                       : "/sys/firmware/devicetree/base/serial-number",
                           serial, sizeof(serial));
    size_t b = read_number(card_file ? card_file : "/sys/block/mmcblk0/device/cid", card,
                           sizeof(card));
    if (!a || !b) return 0;
    size_t n = (size_t)snprintf(both, sizeof(both), "movestar password|%.*s|%.*s", (int)a,
                                serial, (int)b, card);
    uint8_t base[32], key[32];
    mv_sha256(both, n, base);
    memcpy(key, base, 32);
    for (int i = 0; i < STRETCH; i++) mv_hmac_sha256(base, 32, key, 32, key);
    mv_hmac_sha256(key, 32, "encrypt", 7, encrypt);
    mv_hmac_sha256(key, 32, "authenticate", 12, authenticate);
    mv_wipe(serial, sizeof(serial));
    mv_wipe(card, sizeof(card));
    mv_wipe(both, sizeof(both));
    mv_wipe(base, sizeof(base));
    mv_wipe(key, sizeof(key));
    return 1;
}

/* The key stream, one HMAC of nonce and counter per 32 bytes. */
static void crypt_body(const uint8_t key[32], const uint8_t nonce[NONCE], uint8_t *body) {
    uint8_t block[NONCE + 4] = {0}, stream[32];
    memcpy(block, nonce, NONCE);
    for (size_t at = 0; at < BODY; at += 32) {
        block[NONCE + 2] = (uint8_t)(at / 32 >> 8);
        block[NONCE + 3] = (uint8_t)(at / 32);
        mv_hmac_sha256(key, 32, block, sizeof(block), stream);
        for (size_t i = 0; i < 32 && at + i < BODY; i++) body[at + i] ^= stream[i];
    }
    mv_wipe(stream, sizeof(stream));
}

static void tag_of(const uint8_t key[32], const uint8_t *raw, uint8_t out[TAG]) {
    uint8_t data[10 + NONCE + BODY];
    memcpy(data, MV_SEALED_PREFIX, 10);
    memcpy(data + 10, raw, NONCE + BODY);
    mv_hmac_sha256(key, 32, data, sizeof(data), out);
}

static int random_bytes(uint8_t *out, size_t n) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, out + got, n - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    return got == n;
}

int mv_secret_seal(const char *password, size_t len, char out[MV_SEALED_LEN + 1]) {
    uint8_t enc[32], auth[32], raw[RAW] = {0};
    out[0] = '\0';
    if (!len || len > MV_SECRET_MAX || !random_bytes(raw, NONCE) || !device_keys(enc, auth))
        return 0;
    uint8_t *body = raw + NONCE;
    body[0] = (uint8_t)(len >> 8);
    body[1] = (uint8_t)len;
    memcpy(body + 2, password, len); /* the rest stays zero, hiding the length */
    crypt_body(enc, raw, body);
    tag_of(auth, raw, raw + NONCE + BODY);
    memcpy(out, MV_SEALED_PREFIX, 10);
    for (size_t i = 0; i < RAW; i++) snprintf(out + 10 + 2 * i, 3, "%02x", raw[i]);
    mv_wipe(enc, sizeof(enc));
    mv_wipe(auth, sizeof(auth));
    return 1;
}

static size_t trimmed(const char *text, size_t len) {
    while (len && (text[len - 1] == '\n' || text[len - 1] == '\r')) len--;
    return len;
}

int mv_secret_is_sealed(const char *text, size_t len) {
    return trimmed(text, len) == MV_SEALED_LEN && memcmp(text, MV_SEALED_PREFIX, 10) == 0;
}

static int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static mv_secret_status_t unseal(const char *text, char *password, size_t cap) {
    uint8_t enc[32], auth[32], raw[RAW], tag[TAG];
    for (size_t i = 0; i < RAW; i++) {
        int high = hex(text[10 + 2 * i]), low = hex(text[11 + 2 * i]);
        if (high < 0 || low < 0) return MV_SECRET_UNREADABLE;
        raw[i] = (uint8_t)(high << 4 | low);
    }
    if (!device_keys(enc, auth)) return MV_SECRET_UNREADABLE;
    tag_of(auth, raw, tag);
    unsigned differ = 0;
    for (int i = 0; i < TAG; i++) differ |= (unsigned)(tag[i] ^ raw[NONCE + BODY + i]);
    mv_secret_status_t result = MV_SECRET_UNREADABLE;
    if (!differ) {
        uint8_t *body = raw + NONCE;
        crypt_body(enc, raw, body);
        size_t len = (size_t)body[0] << 8 | body[1];
        if (len && len <= MV_SECRET_MAX) {
            if (len >= cap) {
                result = MV_SECRET_TOO_LONG;
            } else {
                memcpy(password, body + 2, len);
                password[len] = '\0';
                result = MV_SECRET_OK;
            }
        }
    }
    mv_wipe(raw, sizeof(raw));
    mv_wipe(enc, sizeof(enc));
    mv_wipe(auth, sizeof(auth));
    return result;
}

mv_secret_status_t mv_secret_open(const char *text, size_t len, char *password, size_t cap) {
    if (!cap) return MV_SECRET_TOO_LONG;
    password[0] = '\0';
    if (mv_secret_is_sealed(text, len)) return unseal(text, password, cap);
    len = trimmed(text, len);
    if (!len || !text[0]) return MV_SECRET_NONE;
    if (len > MV_SECRET_MAX || len >= cap) return MV_SECRET_TOO_LONG;
    memcpy(password, text, len);
    password[len] = '\0';
    return MV_SECRET_OK;
}
