#include "check.h"
#include "md5.h"
#include "ulaw.h"

#include <math.h>

int main(void) {
    char hex[33];
    mv_md5_hex2("", 0, "", 0, hex);
    CHECK(strcmp(hex, "d41d8cd98f00b204e9800998ecf8427e") == 0);
    mv_md5_hex2("a", 1, "bc", 2, hex);
    CHECK(strcmp(hex, "900150983cd24fb0d6963f7d28e17f72") == 0);
    const char *long_text =
        "1234567890123456789012345678901234567890123456789012345678901234567890"
        "1234567890";
    mv_md5_hex2(long_text, 37, long_text + 37, strlen(long_text) - 37, hex);
    CHECK(strcmp(hex, "57edf4a22be3c955ac49da2e2107b67a") == 0);

    /* G.711 reference points */
    CHECK(mv_ulaw_encode(0) == 0xFF && mv_ulaw_decode(0xFF) == 0 && mv_ulaw_decode(0x7F) == 0);
    CHECK(mv_ulaw_decode(0x80) == 32124 && mv_ulaw_decode(0x00) == -32124);
    CHECK(mv_ulaw_encode(32767) == 0x80 && mv_ulaw_encode(-32768) == 0x00);
    for (int c = 0; c < 256; c++) {
        if (c == 0x7F) continue; /* negative zero re-encodes as positive zero */
        CHECK(mv_ulaw_encode(mv_ulaw_decode((uint8_t)c)) == c);
    }
    for (int s = -32768; s <= 32767; s++) {
        int d = mv_ulaw_decode(mv_ulaw_encode((int16_t)s));
        int mag = abs(s) > 32124 ? 32124 : abs(s);
        CHECK(abs(abs(d) - mag) <= 4 + mag / 16);
    }

    /* the transmit ceiling: nothing at or below the level decodes above -5 dBFS */
    double ceiling = 32768.0 * pow(10.0, -5.0 / 20.0);
    int level = mv_ulaw_level_at_or_below(ceiling);
    CHECK(level <= ceiling && level > ceiling * 0.93);
    for (int s = -level; s <= level; s++)
        CHECK(abs(mv_ulaw_decode(mv_ulaw_encode((int16_t)s))) <= ceiling);

    puts("ok");
    return 0;
}
