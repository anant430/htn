#include "htn/pool.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

int pool_init(conn_pool_t *p, size_t capacity) {
    if (capacity == 0)
        return -1;
    p->slots = calloc(capacity, sizeof *p->slots);
    if (!p->slots)
        return -1;
    p->capacity = capacity;
    atomic_store_explicit(&p->in_use, 0, memory_order_relaxed);

    /* Thread the free-list: slot[i].next = &slot[i+1], last -> NULL. */
    for (size_t i = 0; i + 1 < capacity; ++i)
        p->slots[i].next = &p->slots[i + 1];
    p->slots[capacity - 1].next = NULL;
    p->free_head = &p->slots[0];
    return 0;
}

void pool_destroy(conn_pool_t *p) {
    free(p->slots);
    p->slots = NULL;
    p->free_head = NULL;
    p->capacity = 0;
    atomic_store_explicit(&p->in_use, 0, memory_order_relaxed);
}

conn_t *pool_acquire(conn_pool_t *p, int fd) {
    conn_t *c = p->free_head;
    if (!c)
        return NULL; /* exhausted */
    p->free_head = c->next;

    /* Reset the slot to a clean live connection. Zeroing the whole slot is
     * what makes reuse safe: no stale rx bytes, no stale framer state. */
    memset(c, 0, sizeof *c);
    c->in_use = true;
    c->fd = fd;
    c->state = CONN_READING;
    framer_init(&c->fr);

    atomic_store_explicit(&p->in_use, atomic_load_explicit(&p->in_use, memory_order_relaxed) + 1,
                          memory_order_relaxed);
    return c;
}

void pool_release(conn_pool_t *p, conn_t *c) {
    assert(c->in_use && "double free / release of idle conn");
    c->in_use = false;
    c->fd = -1;
    c->next = p->free_head;
    p->free_head = c;
    atomic_store_explicit(&p->in_use, atomic_load_explicit(&p->in_use, memory_order_relaxed) - 1,
                          memory_order_relaxed);
}

size_t pool_in_use(const conn_pool_t *p) {
    return atomic_load_explicit(&p->in_use, memory_order_relaxed);
}
