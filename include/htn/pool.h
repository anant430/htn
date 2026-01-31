#pragma once

#include "htn/conn.h"

#include <stdatomic.h>
#include <stddef.h>

/* Fixed-capacity connection arena with an intrusive free-list.
 *
 * One contiguous calloc at startup, then O(1) acquire/release by pushing and
 * popping the free-list through the `next` pointer already inside conn_t.
 * The steady state does zero malloc/free, so there is no allocator lock, no
 * fragmentation, and no tail latency from an unlucky brk()/mmap() — the
 * arena is also per-worker, so two workers never touch the same cache line.
 *
 * All operations are called from the owning worker thread. `in_use` is a
 * relaxed atomic purely so the admin thread can read it as a gauge. */
typedef struct {
    conn_t *slots;     /* arena: capacity contiguous conn_t */
    conn_t *free_head; /* head of intrusive free-list */
    size_t capacity;
    _Atomic size_t in_use; /* live connection count (for metrics) */
} conn_pool_t;

/* Allocate the arena and thread the free-list. Returns 0 / -1. */
int pool_init(conn_pool_t *p, size_t capacity);

/* Free the whole arena at once. */
void pool_destroy(conn_pool_t *p);

/* O(1) pop. Returns an initialized conn_t for fd, or NULL if exhausted. */
conn_t *pool_acquire(conn_pool_t *p, int fd);

/* O(1) push back onto the free-list. */
void pool_release(conn_pool_t *p, conn_t *c);

/* Live connection count. Safe to call from any thread. */
size_t pool_in_use(const conn_pool_t *p);
