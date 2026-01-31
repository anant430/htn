#pragma once

#include "htn/spsc.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>

/* Asynchronous per-thread logging over an SPSC ring.
 *
 * A worker on the hot path must not call write(2) or touch a stdio lock:
 * one blocking log line stalls every connection that worker owns. Instead
 * each worker formats into its own preallocated slot and pushes a pointer
 * onto its own single-producer ring. One consumer thread drains every ring
 * and does the actual I/O.
 *
 * The ring is bounded, so under a log storm the producer drops records and
 * counts them rather than blocking — losing log lines is strictly better
 * than adding latency to request handling. */

#define LOGREC_SZ 192u /* bytes per record, including the NUL */

typedef struct {
    spsc_t q;
    char *recs;               /* capacity * LOGREC_SZ, owned */
    _Atomic uint64_t dropped; /* records lost to a full ring */
} logring_t;

/* capacity MUST be a power of two. Returns 0 / -1. */
int logring_init(logring_t *lr, size_t capacity);
void logring_free(logring_t *lr);

/* Producer side (one thread per ring). Never blocks, never allocates. */
void logring_post(logring_t *lr, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* Consumer side. Writes at most `max` pending records to `out`.
 * Returns how many were written. */
size_t logring_drain(logring_t *lr, FILE *out, size_t max);

uint64_t logring_dropped(const logring_t *lr);

/* One consumer thread fanning in over n rings. */
typedef struct {
    logring_t *rings;
    int n;
    FILE *out;
    atomic_int stop;
    pthread_t thread;
    int started;
} logmux_t;

int logmux_start(logmux_t *lm, logring_t *rings, int n, FILE *out);
void logmux_stop(logmux_t *lm); /* drains what is left, then joins */
