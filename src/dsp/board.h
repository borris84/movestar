/* A piece of text published by one thread and read by the audio callback,
 * without either waiting: a sequence number is odd while the text changes. */
#ifndef MV_BOARD_H
#define MV_BOARD_H

#include <stdatomic.h>
#include <stddef.h>

typedef struct {
    atomic_uint seq;
    size_t cap, len;
    char *text; /* cap bytes, owned by whoever made the board */
} mv_board_t;

static inline void mv_board_init(mv_board_t *b, char *storage, size_t cap) {
    atomic_init(&b->seq, 0);
    b->cap = cap;
    b->len = 0;
    b->text = storage;
    if (cap) storage[0] = '\0';
}

/* The writer only. Text beyond the board's size is cut off. Writing what is
 * already there changes nothing. */
static inline void mv_board_write(mv_board_t *b, const char *text) {
    size_t n = 0;
    while (text[n] && n + 1 < b->cap) n++;
    size_t same = 0;
    while (same < n && b->text[same] == text[same]) same++;
    if (n == b->len && same == n) return;
    unsigned seq = atomic_load_explicit(&b->seq, memory_order_relaxed);
    atomic_store_explicit(&b->seq, seq + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    for (size_t i = 0; i < n; i++) b->text[i] = text[i];
    b->text[n] = '\0';
    b->len = n;
    atomic_store_explicit(&b->seq, seq + 2, memory_order_release);
}

/* Changes whenever the text does. */
static inline unsigned mv_board_version(const mv_board_t *b) {
    return atomic_load_explicit(&((mv_board_t *)b)->seq, memory_order_acquire) / 2;
}

/* Copy the text. Returns its length, or -1 if it is being changed right now or
 * does not fit in out; *version is that of the text copied. */
static inline int mv_board_read(const mv_board_t *b, char *out, size_t cap,
                                unsigned *version) {
    mv_board_t *m = (mv_board_t *)b;
    unsigned before = atomic_load_explicit(&m->seq, memory_order_acquire);
    size_t n = m->len;
    if ((before & 1u) || n >= cap || n >= m->cap) return -1;
    for (size_t i = 0; i < n; i++) out[i] = m->text[i];
    out[n] = '\0';
    atomic_thread_fence(memory_order_acquire);
    if (atomic_load_explicit(&m->seq, memory_order_relaxed) != before) return -1;
    *version = before / 2;
    return (int)n;
}

#endif
