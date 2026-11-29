/* Single-producer single-consumer ring of fixed-size items. Lock free: safe to
 * use from the audio callback. Capacity is rounded down to what the caller's
 * buffer holds and must be a power of two. */
#ifndef MV_RING_H
#define MV_RING_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    uint8_t *data;
    uint32_t item, capacity;
    _Atomic uint32_t head; /* next to write */
    _Atomic uint32_t tail; /* next to read */
} mv_ring_t;

static inline void mv_ring_init(mv_ring_t *r, void *storage, uint32_t item,
                                uint32_t capacity_pow2) {
    r->data = storage;
    r->item = item;
    r->capacity = capacity_pow2;
    atomic_init(&r->head, 0);
    atomic_init(&r->tail, 0);
}

static inline uint32_t mv_ring_count(mv_ring_t *r) {
    return atomic_load_explicit(&r->head, memory_order_acquire) -
           atomic_load_explicit(&r->tail, memory_order_acquire);
}

/* Returns how many items were written (0..n); the rest did not fit. */
static inline uint32_t mv_ring_write(mv_ring_t *r, const void *src, uint32_t n) {
    uint32_t head = atomic_load_explicit(&r->head, memory_order_relaxed);
    uint32_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    uint32_t room = r->capacity - (head - tail);
    if (n > room) n = room;
    for (uint32_t i = 0; i < n; i++)
        memcpy(r->data + (size_t)((head + i) & (r->capacity - 1)) * r->item,
               (const uint8_t *)src + (size_t)i * r->item, r->item);
    atomic_store_explicit(&r->head, head + n, memory_order_release);
    return n;
}

static inline uint32_t mv_ring_read(mv_ring_t *r, void *dst, uint32_t n) {
    uint32_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    uint32_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    if (n > head - tail) n = head - tail;
    for (uint32_t i = 0; i < n; i++)
        memcpy((uint8_t *)dst + (size_t)i * r->item,
               r->data + (size_t)((tail + i) & (r->capacity - 1)) * r->item, r->item);
    atomic_store_explicit(&r->tail, tail + n, memory_order_release);
    return n;
}

#endif
