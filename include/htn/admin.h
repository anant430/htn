#pragma once

#include "htn/worker.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

/* Admin HTTP surface: /metrics (Prometheus text format), /healthz
 * (liveness) and /ready (readiness). Deliberately on its own port and its
 * own thread so scraping can never contend with request handling, and so a
 * wedged worker still answers a health check truthfully. */
typedef struct {
    uint16_t port;     /* admin port, e.g. 9101 */
    worker_t *workers; /* borrowed: for snapshot */
    int nworkers;
    logring_t *rings; /* borrowed: for dropped-log-record metric */
    int nrings;
    uint64_t start_ns; /* for htn_uptime_seconds */
    atomic_int ready;  /* 0 = not ready, 1 = ready */
    atomic_int stop;   /* set to stop the admin loop */
    pthread_t thread;
    int lfd; /* admin listen socket */
    int started;
} admin_t;

int admin_start(admin_t *a, uint16_t port, worker_t *ws, int n, logring_t *rings, int nrings);
void admin_set_ready(admin_t *a, int ready);
void admin_stop(admin_t *a);

/* Render the Prometheus exposition body for `ws[0..n)` into buf.
 * Exposed for unit tests; the admin thread uses it internally. */
int admin_render_metrics(const admin_t *a, char *buf, size_t cap);
