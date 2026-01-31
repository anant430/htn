#pragma once

#include <stdalign.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef HTN_CACHELINE
#define HTN_CACHELINE 64
#endif

/* Single-producer / single-consumer bounded ring.
 *
 * Wait-free on both sides: no CAS, no locks, no retries. Correctness rests
 * on one acquire/release pair per side, and throughput rests on keeping the
 * two indexes on different cache lines so the producer's store to `head`
 * never invalidates the line the consumer is spinning on (`tail`).
 *
 * Exactly one thread may call spsc_push and exactly one may call spsc_pop. */
typedef struct {
    void **buf;  /* capacity slots */
    size_t mask; /* capacity - 1 (capacity is a power of two) */

    /* Producer's index and consumer's index on separate cache lines. */
    alignas(HTN_CACHELINE) _Atomic size_t head; /* written by producer */
    alignas(HTN_CACHELINE) _Atomic size_t tail; /* written by consumer */
    alignas(HTN_CACHELINE) char _pad;           /* isolate from neighbours */
} spsc_t;

/* capacity MUST be a power of two. Returns 0 / -1. */
int spsc_init(spsc_t *q, size_t capacity);
void spsc_destroy(spsc_t *q);

/* Number of slots (capacity). */
static inline size_t spsc_capacity(const spsc_t *q) {
    return q->mask + 1;
}

/* Producer side. Returns false if full. */
static inline bool spsc_push(spsc_t *q, void *item) {
    size_t head = atomic_load_explicit(&q->head, memory_order_relaxed);
    size_t next = head + 1;
    /* acquire: pair with the consumer's release store to tail, so the slot
       we are about to overwrite is known to have been read already. */
    size_t tail = atomic_load_explicit(&q->tail, memory_order_acquire);
    if (next - tail > q->mask + 1)
        return false; /* full */
    q->buf[head & q->mask] = item;
    /* release: the slot write above must be visible before the consumer
       can observe the new head. */
    atomic_store_explicit(&q->head, next, memory_order_release);
    return true;
}

/* Consumer side. Returns false if empty. */
static inline bool spsc_pop(spsc_t *q, void **out) {
    size_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&q->head, memory_order_acquire);
    if (head == tail)
        return false; /* empty */
    *out = q->buf[tail & q->mask];
    atomic_store_explicit(&q->tail, tail + 1, memory_order_release);
    return true;
}

/* Producer-side only: index of the slot the next push will occupy. Lets a
 * producer format a record straight into its own backing storage and push a
 * pointer to it, with no allocation on the hot path. */
static inline size_t spsc_next_slot(const spsc_t *q) {
    return atomic_load_explicit(&q->head, memory_order_relaxed) & q->mask;
}

/* Producer side: true when the next push would fail. Lets a producer that
 * writes straight into its own slot storage bail out *before* clobbering a
 * record the consumer has not read yet. */
static inline bool spsc_full(spsc_t *q) {
    size_t head = atomic_load_explicit(&q->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&q->tail, memory_order_acquire);
    return head - tail >= q->mask + 1;
}

/* Consumer side, two-phase. spsc_peek hands out the oldest item without
 * releasing its slot; spsc_commit releases it. Splitting the two is what
 * makes it safe for the consumer to read *through* the pointer: the
 * producer cannot reuse the slot until commit. */
static inline bool spsc_peek(spsc_t *q, void **out) {
    size_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&q->head, memory_order_acquire);
    if (head == tail)
        return false; /* empty */
    *out = q->buf[tail & q->mask];
    return true;
}

static inline void spsc_commit(spsc_t *q) {
    size_t tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    atomic_store_explicit(&q->tail, tail + 1, memory_order_release);
}
