#include "check.h"
#include "choice.h"

#include <unistd.h>

int main(void) {
    mv_codec_list_t l = mv_codec_list_parse("slin16,g722,ulaw");
    uint32_t s = 1u << MV_CODEC_SLIN16, g = 1u << MV_CODEC_G722, u = 1u << MV_CODEC_ULAW;
    CHECK(mv_choose_codec(&l, 0, 0) == MV_CODEC_SLIN16);
    CHECK(mv_choose_codec(&l, s, 0) == MV_CODEC_G722);
    CHECK(mv_choose_codec(&l, 0, s | g) == MV_CODEC_ULAW);
    /* memory rules out the rest: try them anyway, but never this attempt's */
    CHECK(mv_choose_codec(&l, u, s | g) == MV_CODEC_SLIN16);
    CHECK(mv_choose_codec(&l, s, s | g | u) == MV_CODEC_G722);
    CHECK(mv_choose_codec(&l, s | g | u, 0) == -1);
    mv_codec_list_t none = {0, {0}};
    CHECK(mv_choose_codec(&none, 0, 0) == -1);

    char path[] = "/tmp/mvchoiceXXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    int64_t now = 1000000;
    CHECK(mv_refusals_load("/nonexistent/x", "1999", now) == 0);
    mv_refusals_add(path, "1999", MV_CODEC_SLIN16, now);
    mv_refusals_add(path, "1999", MV_CODEC_G722, now + 10);
    mv_refusals_add(path, "2000", MV_CODEC_ULAW, now + 20);
    mv_refusals_add(path, "1999", MV_CODEC_G722, now + 30); /* no duplicate */
    CHECK(mv_refusals_load(path, "1999", now + 40) == (s | g));
    CHECK(mv_refusals_load(path, "2000", now + 40) == u);
    CHECK(mv_refusals_load(path, "199", now + 40) == 0);
    mv_refusals_clear(path, "1999", MV_CODEC_SLIN16, now + 40);
    CHECK(mv_refusals_load(path, "1999", now + 50) == g);
    /* forgotten after a day; times in the future are not trusted */
    CHECK(mv_refusals_load(path, "1999", now + 30 + MV_REFUSAL_SECONDS) == 0);
    CHECK(mv_refusals_load(path, "1999", now - 100) == 0);
    /* junk is ignored and the file stays bounded */
    FILE *f = fopen(path, "w");
    fputs("garbage\n1999 nope 5\n1999\n", f);
    fclose(f);
    CHECK(mv_refusals_load(path, "1999", now) == 0);
    for (int i = 0; i < 600; i++) {
        char node[16];
        snprintf(node, sizeof(node), "%d", 10000 + i);
        mv_refusals_add(path, node, MV_CODEC_GSM, now);
    }
    CHECK(mv_refusals_load(path, "10599", now) == (1u << MV_CODEC_GSM));
    f = fopen(path, "r");
    int lines = 0, ch;
    while ((ch = fgetc(f)) != EOF) lines += ch == '\n';
    fclose(f);
    CHECK(lines <= 200);
    unlink(path);
    puts("ok");
    return 0;
}
