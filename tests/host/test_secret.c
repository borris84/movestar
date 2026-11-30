/* The password at rest: published SHA-256 and HMAC values, then sealing. */
#include "appauth.h"
#include "check.h"
#include "secret.h"

#include <sys/stat.h>
#include <unistd.h>

static char dir[256];

static const char *path(const char *name) {
    static char p[4][600];
    static int k;
    k = (k + 1) % 4;
    snprintf(p[k], sizeof(p[k]), "%s/%s", dir, name);
    return p[k];
}

static void put(const char *name, const char *text) {
    FILE *f = fopen(path(name), "w");
    CHECK(f);
    fputs(text, f);
    fclose(f);
}

static void is_hex(const uint8_t *d, const char *expected) {
    char got[65];
    for (int i = 0; i < 32; i++) snprintf(got + 2 * i, 3, "%02x", d[i]);
    CHECK(strcmp(got, expected) == 0);
}

int main(void) {
    uint8_t d[32], key[131];
    /* FIPS 180-4 examples */
    mv_sha256("", 0, d);
    is_hex(d, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    mv_sha256("abc", 3, d);
    is_hex(d, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    mv_sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, d);
    is_hex(d, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    static char million[1000000];
    memset(million, 'a', sizeof(million));
    mv_sha256(million, sizeof(million), d);
    is_hex(d, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    /* RFC 4231 cases 1, 2 and 6 */
    memset(key, 0x0b, 20);
    mv_hmac_sha256(key, 20, "Hi There", 8, d);
    is_hex(d, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    mv_hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, d);
    is_hex(d, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    memset(key, 0xaa, 131);
    mv_hmac_sha256(key, 131, "Test Using Larger Than Block-Size Key - Hash Key First", 54, d);
    is_hex(d, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");

    snprintf(dir, sizeof(dir), "/tmp/mvsecret.XXXXXX");
    CHECK(mkdtemp(dir));
    static char serial[300], card[300];
    snprintf(serial, sizeof(serial), "%s", path("serial"));
    snprintf(card, sizeof(card), "%s", path("cid"));
    FILE *f = fopen(serial, "w"); /* the device tree ends it with a NUL */
    CHECK(f && fwrite("10000000abcdef01", 1, 17, f) == 17);
    fclose(f);
    put("cid", "1b534d4531364742200123456789ab00\n");
    mv_secret_device_files(serial, card);

    static char sealed[MV_SEALED_LEN + 1], second[MV_SEALED_LEN + 1], text[MV_SECRET_FILE_MAX];
    char out[300];
    const char *secret = "Zq9 \"x'\\|~`%$ \xc3\xa9";
    CHECK(mv_secret_seal(secret, strlen(secret), sealed));
    CHECK(strlen(sealed) == MV_SEALED_LEN && mv_secret_is_sealed(sealed, MV_SEALED_LEN));
    CHECK(!strstr(sealed, "Zq9"));
    CHECK(mv_secret_open(sealed, MV_SEALED_LEN, out, sizeof(out)) == MV_SECRET_OK);
    CHECK(strcmp(out, secret) == 0);
    snprintf(text, sizeof(text), "%s\n", sealed);
    CHECK(mv_secret_open(text, strlen(text), out, sizeof(out)) == MV_SECRET_OK);
    /* never the same twice, and the length does not show */
    CHECK(mv_secret_seal(secret, strlen(secret), second) && strcmp(sealed, second) != 0);
    CHECK(mv_secret_seal("a", 1, second) && strlen(second) == MV_SEALED_LEN);
    static char longest[MV_SECRET_MAX + 2];
    memset(longest, 'p', MV_SECRET_MAX + 1);
    CHECK(!mv_secret_seal(longest, MV_SECRET_MAX + 1, second));
    CHECK(!mv_secret_seal("", 0, second));
    CHECK(mv_secret_seal(longest, MV_SECRET_MAX, second));
    CHECK(mv_secret_open(second, MV_SEALED_LEN, out, sizeof(out)) == MV_SECRET_OK);
    CHECK(strlen(out) == MV_SECRET_MAX);
    CHECK(mv_secret_open(second, MV_SEALED_LEN, out, 20) == MV_SECRET_TOO_LONG && !out[0]);

    /* any change at all is noticed: nonce, body, length and tag */
    const size_t at[] = {10, 11, 42, 43, 46, 300, MV_SEALED_LEN - 66, MV_SEALED_LEN - 1};
    for (size_t i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
        memcpy(text, sealed, MV_SEALED_LEN + 1);
        text[at[i]] = text[at[i]] == '0' ? '1' : '0';
        CHECK(mv_secret_open(text, MV_SEALED_LEN, out, sizeof(out)) == MV_SECRET_UNREADABLE);
        CHECK(!out[0]);
    }
    memcpy(text, sealed, MV_SEALED_LEN + 1);
    text[100] = 'x';
    CHECK(mv_secret_open(text, MV_SEALED_LEN, out, sizeof(out)) == MV_SECRET_UNREADABLE);
    /* cut short, it is no longer taken for a sealed one, nor for a password */
    CHECK(mv_secret_open(sealed, MV_SEALED_LEN - 2, out, sizeof(out)) == MV_SECRET_TOO_LONG);

    /* as typed */
    CHECK(mv_secret_open("  spaced pw \r\n", 14, out, sizeof(out)) == MV_SECRET_OK);
    CHECK(strcmp(out, "  spaced pw ") == 0);
    CHECK(mv_secret_open("\n", 1, out, sizeof(out)) == MV_SECRET_NONE);
    CHECK(mv_secret_open("mvsealed1:short", 15, out, sizeof(out)) == MV_SECRET_OK);

    /* login reads a sealed password */
    put("config.json", "{\"callsign\":\"n0call\"}");
    CHECK(mkdir(path("secrets"), 0700) == 0);
    put("secrets/password.txt", sealed);
    char call[80];
    CHECK(mv_appauth_load_credentials(dir, call, sizeof(call), out, sizeof(out)) == MV_AUTH_OK);
    CHECK(strcmp(out, secret) == 0);

    /* another card: not readable there, and it says so */
    put("cid", "ffffffffffffffffffffffffffffffff\n");
    CHECK(mv_secret_open(sealed, MV_SEALED_LEN, out, sizeof(out)) == MV_SECRET_UNREADABLE);
    CHECK(mv_appauth_load_credentials(dir, call, sizeof(call), out, sizeof(out)) ==
          MV_AUTH_PASSWORD_UNREADABLE);
    CHECK(!out[0]);
    /* a device that gives only one number, or none */
    put("cid", "1b534d4531364742200123456789ab00\n");
    mv_secret_device_files(serial, "/nonexistent");
    CHECK(!mv_secret_seal("a", 1, second));
    CHECK(mv_secret_open(sealed, MV_SEALED_LEN, out, sizeof(out)) == MV_SECRET_UNREADABLE);
    put("cid", "\n");
    mv_secret_device_files(serial, card);
    CHECK(!mv_secret_seal("a", 1, second));

    char cmd[300];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    CHECK(system(cmd) == 0);
    puts("ok");
    return 0;
}
