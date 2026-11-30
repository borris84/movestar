/* Text handed from one thread to another without waiting. */
#include "board.h"
#include "check.h"

#include <pthread.h>
#include <unistd.h>

static char storage[256];
static mv_board_t board;
static atomic_int stop;

/* Each text is one letter repeated, so a torn copy shows. */
static void *writer(void *arg) {
    (void)arg;
    char text[200];
    for (int i = 0; !atomic_load(&stop); i++) {
        int n = 1 + i % 180;
        memset(text, 'a' + i % 26, (size_t)n);
        text[n] = '\0';
        mv_board_write(&board, text);
        if (i % 4 == 0) usleep(1); /* sometimes leave the reader room */
    }
    return NULL;
}

int main(void) {
    mv_board_init(&board, storage, sizeof(storage));
    char out[256];
    unsigned v = 99;
    CHECK(mv_board_read(&board, out, sizeof(out), &v) == 0 && v == 0 && !out[0]);
    mv_board_write(&board, "");
    CHECK(mv_board_version(&board) == 0);
    mv_board_write(&board, "T2000");
    CHECK(mv_board_version(&board) == 1);
    mv_board_write(&board, "T2000"); /* the same list again */
    CHECK(mv_board_version(&board) == 1);
    CHECK(mv_board_read(&board, out, sizeof(out), &v) == 5 && v == 1);
    CHECK(strcmp(out, "T2000") == 0);
    mv_board_write(&board, "T200"); /* shorter is a change */
    CHECK(mv_board_version(&board) == 2);
    CHECK(mv_board_read(&board, out, 4, &v) == -1);
    static char big[400];
    memset(big, 'z', sizeof(big) - 1);
    mv_board_write(&board, big);
    CHECK(mv_board_read(&board, out, sizeof(out), &v) == 255);

    pthread_t t;
    CHECK(pthread_create(&t, NULL, writer, NULL) == 0);
    int good = 0;
    for (int i = 0; i < 200000; i++) {
        int n = mv_board_read(&board, out, sizeof(out), &v);
        if (n <= 0) continue;
        for (int k = 1; k < n; k++) CHECK(out[k] == out[0]);
        CHECK((int)strlen(out) == n);
        good++;
    }
    atomic_store(&stop, 1);
    pthread_join(t, NULL);
    CHECK(good > 100);
    puts("ok");
    return 0;
}
