#pragma once

#include "htn/hdr.h"
#include "htn/logring.h"
#include "htn/pool.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

/* Per-worker counters. Relaxed atomics with exactly one writer (the owning
 * worker), so the admin thread can snapshot them without a lock and without
 * a ThreadSanitizer report. Nothing on the hot path takes a mutex. */
typedef struct {
    hdr_t latency; /* server-side handling latency, ns */
    _Atomic uint64_t requests;
    _Atomic uint64_t bytes_in;
    _Atomic uint64_t bytes_out;
    _Atomic uint64_t accepts;
    _Atomic uint64_t closes;
    _Atomic uint64_t errors; /* protocol violations + I/O failures */
} worker_metrics;

typedef struct {
    int id;
    uint16_t port;
    size_t pool_cap;
    int core; /* CPU this worker is pinned to, -1 if unpinned */
    pthread_t thread;

    /* Owned by the worker thread: */
    int lfd; /* SO_REUSEPORT listen socket */
    int epfd;
    int wakefd; /* eventfd: main thread posts here to stop us */
    conn_pool_t pool;
    logring_t *log; /* borrowed: this worker's async log ring */

    worker_metrics m;
} worker_t;

/* Set up the worker's sockets/epoll/pool (called on the main thread).
 * `core` < 0 disables pinning. `log` may be NULL (falls back to stdio). */
int worker_init(worker_t *w, int id, uint16_t port, size_t pool_cap, int core, logring_t *log);

/* pthread entry point; runs the worker's epoll loop until wakefd fires. */
void *worker_main(void *arg);

/* Ask the worker to stop (post its eventfd). */
void worker_stop(worker_t *w);

/* Release the worker's resources after join. */
void worker_destroy(worker_t *w);

/* Pin the calling thread to a single CPU core. Returns 0 / -1. */
int worker_pin_to_core(int core);

/* Event handlers — exposed so the integration tests can drive them. */
void worker_accept_all(worker_t *w);
void worker_handle_client(worker_t *w, conn_t *c, uint32_t events);

/* Merge every worker's metrics into *out. Read-only over the workers, so it
 * is safe to call from another thread with acceptable staleness. */
void workers_snapshot(worker_t *ws, int n, worker_metrics *out);
