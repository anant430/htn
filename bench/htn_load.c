/* htn_load - constant-rate, coordinated-omission-corrected load generator.
 *
 * Two things make a client-side latency number trustworthy, and naive
 * benchmarks usually get both wrong:
 *
 *  1. Open loop. A closed-loop client ("send, wait for reply, send again")
 *     slows its own request rate down exactly when the server gets slow, so
 *     the queue never builds and the tail never shows up. This one holds a
 *     fixed schedule regardless of how the server is doing.
 *
 *  2. Coordinated-omission correction. Latency is measured from the moment a
 *     request was *due* to go out, not the moment it actually did. If the
 *     client is late because the previous reply was late, that delay belongs
 *     in the histogram - the same correction wrk2 applies.
 *
 * Connections are multiplexed over epoll (a handful of threads for thousands
 * of connections) so the generator does not become the bottleneck it is
 * supposed to be measuring.
 *
 * usage: htn_load <host> <port> <conns> <rate_per_sec> <seconds> [threads]
 */

#include "htn/hdr.h"
#include "htn/proto.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_EVENTS 256

static const char *HOST;
static int PORT, CONNS, THREADS;
static long RATE, SECS;

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

typedef struct {
    int fd;
    uint64_t due_ns;  /* when the next request is scheduled to go out */
    uint64_t sent_at; /* intended send time of the in-flight request */
    int inflight;
    uint8_t rbuf[64];
    size_t rlen;
} lconn_t;

typedef struct {
    int id;
    int nconns;
    lconn_t *conns;
    int epfd;
    hdr_t h;
    uint64_t sent, recv, errors;
    uint64_t start_ns, end_ns;
    uint64_t interval_ns; /* per-connection send interval */
    pthread_t thread;
} lthread_t;

static int dial(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)PORT)};
    if (inet_pton(AF_INET, HOST, &a.sin_addr) != 1) {
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        close(fd);
        return -1;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}

static void send_ping(lthread_t *t, lconn_t *c, uint64_t due) {
    uint8_t req[HTN_HDR_SIZE];
    htn_header_t h = {HTN_MAGIC, HTN_VERSION, HTN_PING, 0};
    htn_header_encode(&h, req);
    ssize_t w = write(c->fd, req, sizeof req);
    if (w != (ssize_t)sizeof req) {
        t->errors++;
        return;
    }
    c->inflight = 1;
    c->sent_at = due; /* scheduled time, not actual: the correction */
    t->sent++;
}

static void *runner(void *arg) {
    lthread_t *t = arg;
    hdr_reset(&t->h);

    t->epfd = epoll_create1(0);
    for (int i = 0; i < t->nconns; ++i) {
        lconn_t *c = &t->conns[i];
        c->fd = dial();
        if (c->fd < 0) {
            t->errors++;
            continue;
        }
        struct epoll_event e = {.events = EPOLLIN, .data = {.ptr = c}};
        epoll_ctl(t->epfd, EPOLL_CTL_ADD, c->fd, &e);
        /* Stagger first sends across one interval so the whole fleet does
         * not fire on the same tick. */
        c->due_ns =
            t->start_ns + (t->interval_ns * (uint64_t)i) / (uint64_t)(t->nconns ? t->nconns : 1);
    }

    struct epoll_event evs[MAX_EVENTS];

    while (now_ns() < t->end_ns) {
        uint64_t now = now_ns();
        uint64_t next = t->end_ns;

        /* Fire everything that is due. A connection that still has a request
         * in flight keeps its schedule; the skipped send surfaces as extra
         * latency on the outstanding one instead of vanishing. */
        for (int i = 0; i < t->nconns; ++i) {
            lconn_t *c = &t->conns[i];
            if (c->fd < 0)
                continue;
            if (c->due_ns <= now && !c->inflight) {
                send_ping(t, c, c->due_ns);
                c->due_ns += t->interval_ns;
            }
            if (c->due_ns < next)
                next = c->due_ns;
        }

        now = now_ns();
        int timeout_ms = (next > now) ? (int)((next - now) / 1000000ull) : 0;
        if (timeout_ms > 50)
            timeout_ms = 50;

        int n = epoll_wait(t->epfd, evs, MAX_EVENTS, timeout_ms);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }

        uint64_t rx_at = now_ns();
        for (int i = 0; i < n; ++i) {
            lconn_t *c = evs[i].data.ptr;
            ssize_t r = read(c->fd, c->rbuf + c->rlen, sizeof c->rbuf - c->rlen);
            if (r <= 0) {
                epoll_ctl(t->epfd, EPOLL_CTL_DEL, c->fd, NULL);
                close(c->fd);
                c->fd = -1;
                t->errors++;
                continue;
            }
            c->rlen += (size_t)r;
            while (c->rlen >= HTN_HDR_SIZE) {
                hdr_record(&t->h, rx_at - c->sent_at);
                t->recv++;
                c->inflight = 0;
                c->rlen -= HTN_HDR_SIZE;
                if (c->rlen)
                    memmove(c->rbuf, c->rbuf + HTN_HDR_SIZE, c->rlen);
            }
        }
    }

    for (int i = 0; i < t->nconns; ++i)
        if (t->conns[i].fd >= 0)
            close(t->conns[i].fd);
    close(t->epfd);
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 6) {
        fprintf(stderr, "usage: %s host port conns rate_per_sec seconds [threads]\n", argv[0]);
        return 2;
    }
    HOST = argv[1];
    PORT = atoi(argv[2]);
    CONNS = atoi(argv[3]);
    RATE = atol(argv[4]);
    SECS = atol(argv[5]);
    THREADS = (argc > 6) ? atoi(argv[6]) : 8;

    if (CONNS < 1 || RATE < 1 || SECS < 1) {
        fprintf(stderr, "bad arguments\n");
        return 2;
    }
    if (THREADS < 1)
        THREADS = 1;
    if (THREADS > CONNS)
        THREADS = CONNS;

    lthread_t *ts = calloc((size_t)THREADS, sizeof *ts);
    lconn_t *conns = calloc((size_t)CONNS, sizeof *conns);
    if (!ts || !conns) {
        fprintf(stderr, "out of memory\n");
        return 1;
    }

    /* Per-connection interval, so the fleet as a whole targets RATE. */
    uint64_t interval = (uint64_t)((1e9 * (double)CONNS) / (double)RATE);
    uint64_t t0 = now_ns() + 50 * 1000 * 1000; /* short connect runway */
    uint64_t tend = t0 + (uint64_t)SECS * 1000000000ull;

    int base = CONNS / THREADS, rem = CONNS % THREADS, off = 0;
    for (int i = 0; i < THREADS; ++i) {
        ts[i].id = i;
        ts[i].nconns = base + (i < rem ? 1 : 0);
        ts[i].conns = conns + off;
        ts[i].interval_ns = interval;
        ts[i].start_ns = t0;
        ts[i].end_ns = tend;
        off += ts[i].nconns;
        pthread_create(&ts[i].thread, NULL, runner, &ts[i]);
    }

    hdr_t all;
    hdr_reset(&all);
    uint64_t sent = 0, recv = 0, errors = 0;
    for (int i = 0; i < THREADS; ++i) {
        pthread_join(ts[i].thread, NULL);
        hdr_merge(&all, &ts[i].h);
        sent += ts[i].sent;
        recv += ts[i].recv;
        errors += ts[i].errors;
    }

    double secs = (double)SECS;
    printf("conns=%d threads=%d target_rate=%ld  achieved=%.0f RPS over %.1fs  "
           "sent=%llu recv=%llu errors=%llu\n",
           CONNS, THREADS, RATE, (double)recv / secs, secs, (unsigned long long)sent,
           (unsigned long long)recv, (unsigned long long)errors);
    printf("p50=%.3fms p90=%.3fms p99=%.3fms p99.9=%.3fms max=%.3fms\n",
           (double)hdr_percentile(&all, 50.0) / 1e6, (double)hdr_percentile(&all, 90.0) / 1e6,
           (double)hdr_percentile(&all, 99.0) / 1e6, (double)hdr_percentile(&all, 99.9) / 1e6,
           (double)hdr_max(&all) / 1e6);

    free(ts);
    free(conns);
    return 0;
}
