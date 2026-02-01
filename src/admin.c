#include "htn/admin.h"

#include "htn/hdr.h"
#include "htn/log.h"
#include "htn/net.h"
#include "htn/version.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define ADMIN_ACCEPT_TIMEOUT_MS 200

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* ---- Prometheus exposition --------------------------------------------- */

int admin_render_metrics(const admin_t *a, char *buf, size_t cap) {
    worker_metrics m;
    workers_snapshot(a->workers, a->nworkers, &m);

    uint64_t active = 0;
    for (int i = 0; i < a->nworkers; ++i)
        active += pool_in_use(&a->workers[i].pool);

    uint64_t dropped = 0;
    for (int i = 0; i < a->nrings; ++i)
        dropped += logring_dropped(&a->rings[i]);

    /* Latency is stored in nanoseconds; Prometheus convention is seconds. */
    double p50 = (double)hdr_percentile(&m.latency, 50.0) / 1e9;
    double p90 = (double)hdr_percentile(&m.latency, 90.0) / 1e9;
    double p99 = (double)hdr_percentile(&m.latency, 99.0) / 1e9;
    double p999 = (double)hdr_percentile(&m.latency, 99.9) / 1e9;
    double lmax = (double)hdr_max(&m.latency) / 1e9;
    double lsum = (double)atomic_load(&m.latency.sum) / 1e9;
    double up = (double)(now_ns() - a->start_ns) / 1e9;

    int n = snprintf(
        buf, cap,
        "# HELP htn_build_info Build metadata; value is always 1.\n"
        "# TYPE htn_build_info gauge\n"
        "htn_build_info{version=\"%s\"} 1\n"
        "# HELP htn_uptime_seconds Seconds since the server started.\n"
        "# TYPE htn_uptime_seconds gauge\n"
        "htn_uptime_seconds %.3f\n"
        "# HELP htn_workers Number of per-core worker threads.\n"
        "# TYPE htn_workers gauge\n"
        "htn_workers %d\n"
        "# HELP htn_requests_total Total protocol frames answered.\n"
        "# TYPE htn_requests_total counter\n"
        "htn_requests_total %llu\n"
        "# HELP htn_bytes_in_total Bytes received.\n"
        "# TYPE htn_bytes_in_total counter\n"
        "htn_bytes_in_total %llu\n"
        "# HELP htn_bytes_out_total Bytes sent.\n"
        "# TYPE htn_bytes_out_total counter\n"
        "htn_bytes_out_total %llu\n"
        "# HELP htn_connections_accepted_total Connections accepted.\n"
        "# TYPE htn_connections_accepted_total counter\n"
        "htn_connections_accepted_total %llu\n"
        "# HELP htn_connections_closed_total Connections closed.\n"
        "# TYPE htn_connections_closed_total counter\n"
        "htn_connections_closed_total %llu\n"
        "# HELP htn_connections_active Connections currently held in worker pools.\n"
        "# TYPE htn_connections_active gauge\n"
        "htn_connections_active %llu\n"
        "# HELP htn_errors_total Protocol violations and I/O failures.\n"
        "# TYPE htn_errors_total counter\n"
        "htn_errors_total %llu\n"
        "# HELP htn_log_records_dropped_total Log records dropped by a full ring.\n"
        "# TYPE htn_log_records_dropped_total counter\n"
        "htn_log_records_dropped_total %llu\n"
        "# HELP htn_request_latency_seconds Server-side handling latency.\n"
        "# TYPE htn_request_latency_seconds summary\n"
        "htn_request_latency_seconds{quantile=\"0.5\"} %.9f\n"
        "htn_request_latency_seconds{quantile=\"0.9\"} %.9f\n"
        "htn_request_latency_seconds{quantile=\"0.99\"} %.9f\n"
        "htn_request_latency_seconds{quantile=\"0.999\"} %.9f\n"
        "htn_request_latency_seconds_sum %.9f\n"
        "htn_request_latency_seconds_count %llu\n"
        "# HELP htn_request_latency_seconds_max Largest handling latency seen.\n"
        "# TYPE htn_request_latency_seconds_max gauge\n"
        "htn_request_latency_seconds_max %.9f\n",
        HTN_VERSION_STRING, up, a->nworkers, (unsigned long long)atomic_load(&m.requests),
        (unsigned long long)atomic_load(&m.bytes_in), (unsigned long long)atomic_load(&m.bytes_out),
        (unsigned long long)atomic_load(&m.accepts), (unsigned long long)atomic_load(&m.closes),
        (unsigned long long)active, (unsigned long long)atomic_load(&m.errors),
        (unsigned long long)dropped, p50, p90, p99, p999, lsum,
        (unsigned long long)hdr_count(&m.latency), lmax);

    return n;
}

/* ---- tiny HTTP/1.1 responder ------------------------------------------- */

static void write_all(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) {
            if (w < 0 && errno == EINTR)
                continue;
            return;
        }
        p += w;
        n -= (size_t)w;
    }
}

static void respond(int fd, int code, const char *status, const char *ctype, const char *body,
                    size_t blen) {
    char hdr[256];
    int hn = snprintf(hdr, sizeof hdr,
                      "HTTP/1.1 %d %s\r\n"
                      "Content-Type: %s\r\n"
                      "Content-Length: %zu\r\n"
                      "Connection: close\r\n"
                      "\r\n",
                      code, status, ctype, blen);
    if (hn > 0)
        write_all(fd, hdr, (size_t)hn);
    if (body && blen)
        write_all(fd, body, blen);
}

static void handle_conn(admin_t *a, int cfd) {
    char req[2048];
    ssize_t n = read(cfd, req, sizeof req - 1);
    if (n <= 0) {
        close(cfd);
        return;
    }
    req[n] = '\0';

    /* Parse "METHOD PATH VERSION" from the request line. Anything richer
     * belongs in a real HTTP server, not on a metrics side-channel. */
    char method[8] = {0}, path[128] = {0};
    if (sscanf(req, "%7s %127s", method, path) != 2) {
        respond(cfd, 400, "Bad Request", "text/plain", "bad request\n", 12);
        close(cfd);
        return;
    }
    if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) {
        respond(cfd, 405, "Method Not Allowed", "text/plain", "GET only\n", 9);
        close(cfd);
        return;
    }

    if (strcmp(path, "/healthz") == 0) {
        /* Liveness: the process is up and its admin thread is scheduling.
         * Deliberately says nothing about readiness. */
        respond(cfd, 200, "OK", "text/plain", "ok\n", 3);
    } else if (strcmp(path, "/ready") == 0) {
        if (atomic_load(&a->ready))
            respond(cfd, 200, "OK", "text/plain", "ready\n", 6);
        else
            respond(cfd, 503, "Service Unavailable", "text/plain", "not ready\n", 10);
    } else if (strcmp(path, "/metrics") == 0) {
        char body[8192];
        int bn = admin_render_metrics(a, body, sizeof body);
        if (bn < 0 || (size_t)bn >= sizeof body)
            respond(cfd, 500, "Internal Server Error", "text/plain", "render\n", 7);
        else
            respond(cfd, 200, "OK", "text/plain; version=0.0.4", body, (size_t)bn);
    } else if (strcmp(path, "/") == 0) {
        static const char idx[] = "htn admin\n"
                                  "  GET /metrics   Prometheus exposition\n"
                                  "  GET /healthz   liveness\n"
                                  "  GET /ready     readiness\n";
        respond(cfd, 200, "OK", "text/plain", idx, sizeof idx - 1);
    } else {
        respond(cfd, 404, "Not Found", "text/plain", "not found\n", 10);
    }
    close(cfd);
}

static void *admin_main(void *arg) {
    admin_t *a = arg;
    log_info("admin http on :%u (/metrics /healthz /ready)", (unsigned)a->port);

    while (!atomic_load_explicit(&a->stop, memory_order_acquire)) {
        /* Poll before accept so a stop request is honoured within one
         * timeout instead of blocking until the next scrape arrives. */
        struct pollfd pfd = {.fd = a->lfd, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1, ADMIN_ACCEPT_TIMEOUT_MS);
        if (pr <= 0)
            continue;

        int cfd = accept(a->lfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            break;
        }
        handle_conn(a, cfd);
    }
    return NULL;
}

int admin_start(admin_t *a, uint16_t port, worker_t *ws, int n, logring_t *rings, int nrings) {
    memset(a, 0, sizeof *a);
    a->port = port;
    a->workers = ws;
    a->nworkers = n;
    a->rings = rings;
    a->nrings = nrings;
    a->start_ns = now_ns();
    atomic_store(&a->ready, 0);
    atomic_store(&a->stop, 0);

    a->lfd = net_make_listen_socket(port);
    if (a->lfd < 0)
        return -1;
    if (net_set_nonblocking(a->lfd) < 0) {
        close(a->lfd);
        a->lfd = -1;
        return -1;
    }

    if (pthread_create(&a->thread, NULL, admin_main, a) != 0) {
        close(a->lfd);
        a->lfd = -1;
        return -1;
    }
    a->started = 1;
    return 0;
}

void admin_set_ready(admin_t *a, int ready) {
    atomic_store(&a->ready, ready);
}

void admin_stop(admin_t *a) {
    if (!a->started)
        return;
    atomic_store_explicit(&a->stop, 1, memory_order_release);
    pthread_join(a->thread, NULL);
    a->started = 0;
    if (a->lfd >= 0) {
        close(a->lfd);
        a->lfd = -1;
    }
}
