#include "htn/worker.h"

#include "htn/conn.h"
#include "htn/events.h"
#include "htn/framer.h"
#include "htn/log.h"
#include "htn/net.h"
#include "htn/proto.h"

#include <errno.h>
#include <sched.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_EVENTS 512

/* Edge-triggered + oneshot is the combination that makes a share-nothing
 * design safe: a connection is owned by exactly one worker, and after an
 * event fires it is disarmed until that worker re-arms it, so the same fd
 * can never be handed to two threads at once. The price is that every path
 * out of the handler must either re-arm or close. */
#define CLIENT_BASE (EPOLLET | EPOLLONESHOT | EPOLLRDHUP)

/* Tag infra fds vs client conns on the same epoll set. */
enum fd_kind { KIND_LISTEN = 1, KIND_WAKE = 2 };
typedef struct {
    enum fd_kind kind;
} infra_tag;

static infra_tag TAG_LISTEN = {KIND_LISTEN};
static infra_tag TAG_WAKE = {KIND_WAKE};

/* ---- small helpers ----------------------------------------------------- */

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static inline void bump(_Atomic uint64_t *p, uint64_t by) {
    /* Single writer per worker: relaxed load/store is a correct increment
     * and avoids a locked read-modify-write on the hot path. */
    atomic_store_explicit(p, atomic_load_explicit(p, memory_order_relaxed) + by,
                          memory_order_relaxed);
}

/* Log through the worker's own async ring when one is attached, so the hot
 * path never enters stdio or issues a write(2). */
#define wlog(w, ...)                                                                               \
    do {                                                                                           \
        if ((w)->log)                                                                              \
            logring_post((w)->log, " " __VA_ARGS__);                                               \
        else                                                                                       \
            log_info(__VA_ARGS__);                                                                 \
    } while (0)

static int ep_add(int epfd, int fd, uint32_t ev, void *ptr) {
    struct epoll_event e = {.events = ev, .data = {.ptr = ptr}};
    return epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &e);
}

static int ep_rearm(worker_t *w, conn_t *c, uint32_t rw) {
    struct epoll_event e = {.events = CLIENT_BASE | rw, .data = {.ptr = c}};
    return epoll_ctl(w->epfd, EPOLL_CTL_MOD, c->fd, &e);
}

static void worker_close(worker_t *w, conn_t *c) {
    epoll_ctl(w->epfd, EPOLL_CTL_DEL, c->fd, NULL);
    close(c->fd);
    pool_release(&w->pool, c);
    bump(&w->m.closes, 1);
}

/* ---- lifecycle --------------------------------------------------------- */

int worker_init(worker_t *w, int id, uint16_t port, size_t pool_cap, int core, logring_t *log) {
    memset(w, 0, sizeof *w);
    w->id = id;
    w->port = port;
    w->pool_cap = pool_cap;
    w->core = core;
    w->log = log;
    w->lfd = w->epfd = w->wakefd = -1;

    w->lfd = net_make_reuseport_socket(port);
    if (w->lfd < 0)
        return -1;
    w->epfd = epoll_create1(EPOLL_CLOEXEC);
    if (w->epfd < 0)
        return -1;
    w->wakefd = ev_make_eventfd();
    if (w->wakefd < 0)
        return -1;
    if (pool_init(&w->pool, pool_cap) < 0)
        return -1;
    hdr_reset(&w->m.latency);

    /* Listen socket stays level-triggered: one accept storm per worker is
     * cheap, and LT means a connection that arrives while we are mid-drain
     * re-notifies instead of being silently stranded. Clients are ET. */
    if (ep_add(w->epfd, w->lfd, EPOLLIN, &TAG_LISTEN) < 0)
        return -1;
    if (ep_add(w->epfd, w->wakefd, EPOLLIN, &TAG_WAKE) < 0)
        return -1;
    return 0;
}

int worker_pin_to_core(int core) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET((size_t)core, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof set, &set) == 0 ? 0 : -1;
}

void worker_stop(worker_t *w) {
    ev_eventfd_post(w->wakefd);
}

void worker_destroy(worker_t *w) {
    pool_destroy(&w->pool);
    if (w->lfd >= 0)
        close(w->lfd);
    if (w->wakefd >= 0)
        close(w->wakefd);
    if (w->epfd >= 0)
        close(w->epfd);
    w->lfd = w->epfd = w->wakefd = -1;
}

/* ---- accept path ------------------------------------------------------- */

void worker_accept_all(worker_t *w) {
    for (;;) {
        int cfd = accept4(w->lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return; /* drained */
            if (errno == EINTR)
                continue;
            if (errno == ECONNABORTED)
                continue; /* client left the queue */
            /* EMFILE/ENFILE: out of descriptors. Returning keeps the loop
             * alive; the pending connection stays queued for the next tick
             * rather than spinning here on a failure we cannot fix. */
            bump(&w->m.errors, 1);
            return;
        }

        net_set_nodelay(cfd);

        conn_t *c = pool_acquire(&w->pool, cfd);
        if (!c) { /* pool exhausted: shed, do not queue */
            close(cfd);
            bump(&w->m.errors, 1);
            continue;
        }

        struct epoll_event e = {.events = CLIENT_BASE | EPOLLIN, .data = {.ptr = c}};
        if (epoll_ctl(w->epfd, EPOLL_CTL_ADD, cfd, &e) < 0) {
            pool_release(&w->pool, c);
            close(cfd);
            bump(&w->m.errors, 1);
            continue;
        }
        bump(&w->m.accepts, 1);
    }
}

/* ---- data path --------------------------------------------------------- */

/* Append one frame to the transmit buffer. Returns 0, or -1 if it does not fit. */
static int emit(conn_t *c, uint8_t type, const uint8_t *pay, uint32_t len) {
    if ((size_t)(CONN_BUF_SZ - c->tx_len) < (size_t)HTN_HDR_SIZE + len)
        return -1;
    htn_header_t h = {HTN_MAGIC, HTN_VERSION, type, len};
    htn_header_encode(&h, c->tx_buf + c->tx_len);
    c->tx_len += HTN_HDR_SIZE;
    if (len) {
        memcpy(c->tx_buf + c->tx_len, pay, len);
        c->tx_len += len;
    }
    return 0;
}

/* Read until EAGAIN. Returns 0 (drained), 1 (peer sent FIN), -1 (fatal). */
static int drain_read(worker_t *w, conn_t *c) {
    for (;;) {
        if (c->rx_len == CONN_BUF_SZ)
            return 0; /* full; parse before more */
        ssize_t n = read(c->fd, c->rx_buf + c->rx_len, (size_t)(CONN_BUF_SZ - c->rx_len));
        if (n == 0)
            return 1; /* orderly close */
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return 0;
            return -1;
        }
        c->rx_len += (uint32_t)n;
        bump(&w->m.bytes_in, (uint64_t)n);
    }
}

/* Parse and answer whatever complete frames are buffered.
 * Returns 0 (rx drained or waiting on more bytes), 1 (stopped early: no
 * transmit room), -1 (protocol violation - caller must close). */
static int process_frames(worker_t *w, conn_t *c, uint64_t t0) {
    size_t off = 0;
    int rc = 0;

    while (off < c->rx_len) {
        /* Only start a frame we are certain we can answer in full: the
         * response path has no partial-frame state to unwind. */
        if ((size_t)(CONN_BUF_SZ - c->tx_len) < (size_t)HTN_HDR_SIZE + HTN_MAX_PAYLOAD) {
            rc = 1;
            break;
        }

        size_t avail = c->rx_len - off;
        htn_header_t h;
        const uint8_t *pay = NULL;
        frame_result_t r = framer_push(&c->fr, c->rx_buf + off, &avail, &h, &pay);
        off += avail;

        if (r == FRAME_ERR) {
            rc = -1;
            break;
        }
        if (r == FRAME_NONE)
            break; /* buffered; need more */

        switch (h.type) {
        case HTN_PING:
            if (emit(c, HTN_PONG, NULL, 0) < 0)
                rc = 1;
            break;
        case HTN_ECHO:
            if (emit(c, HTN_ECHO, pay, h.payload_len) < 0)
                rc = 1;
            break;
        default:
            (void)emit(c, HTN_ERROR, NULL, 0);
            rc = -1;
            break;
        }
        if (rc)
            break;

        hdr_record(&w->m.latency, now_ns() - t0);
        bump(&w->m.requests, 1);
    }

    /* Compact whatever the framer did not take. */
    if (off) {
        if (off < c->rx_len)
            memmove(c->rx_buf, c->rx_buf + off, c->rx_len - off);
        c->rx_len -= (uint32_t)off;
    }
    return rc;
}

/* Write until EAGAIN. Returns 0 / -1. *want_out is set when bytes remain. */
static int flush_write(worker_t *w, conn_t *c, int *want_out) {
    *want_out = 0;
    while (c->tx_off < c->tx_len) {
        ssize_t n = write(c->fd, c->tx_buf + c->tx_off, (size_t)(c->tx_len - c->tx_off));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                *want_out = 1;
                c->state = CONN_WRITING;
                return 0;
            }
            return -1;
        }
        c->tx_off += (uint32_t)n;
        bump(&w->m.bytes_out, (uint64_t)n);
    }
    c->tx_len = c->tx_off = 0;
    c->state = CONN_READING;
    return 0;
}

void worker_handle_client(worker_t *w, conn_t *c, uint32_t ev) {
    /* One timestamp per wakeup: the histogram measures the server's own
     * handling cost (event dequeue to response queued), not the client
     * round trip, which the load generator measures separately. */
    const uint64_t t0 = now_ns();

    if (ev & (EPOLLERR | EPOLLHUP)) {
        worker_close(w, c);
        return;
    }

    int peer_gone = (ev & EPOLLRDHUP) != 0;

    if (ev & EPOLLIN) {
        int rc = drain_read(w, c);
        if (rc < 0) {
            bump(&w->m.errors, 1);
            worker_close(w, c);
            return;
        }
        if (rc == 1)
            peer_gone = 1;
    }

    int want_out = 0;
    for (;;) {
        int pr = process_frames(w, c, t0);
        if (pr < 0) {
            /* Best-effort ERROR frame so the client learns why, then close. */
            (void)flush_write(w, c, &want_out);
            bump(&w->m.errors, 1);
            worker_close(w, c);
            return;
        }
        if (flush_write(w, c, &want_out) < 0) {
            bump(&w->m.errors, 1);
            worker_close(w, c);
            return;
        }
        /* Re-run only when the transmit buffer was the blocker and draining
         * it actually freed room; otherwise we would spin. */
        if (pr == 0 || want_out || c->rx_len == 0)
            break;
    }

    if (peer_gone && c->tx_off >= c->tx_len) {
        worker_close(w, c);
        return;
    }

    uint32_t rw = EPOLLIN;
    if (want_out)
        rw |= EPOLLOUT;
    if (ep_rearm(w, c, rw) < 0) {
        bump(&w->m.errors, 1);
        worker_close(w, c);
    }
}

/* ---- event loop -------------------------------------------------------- */

void *worker_main(void *arg) {
    worker_t *w = arg;
    struct epoll_event events[MAX_EVENTS];

    if (w->core >= 0 && worker_pin_to_core(w->core) < 0)
        wlog(w, "worker %d: pin to core %d failed", w->id, w->core);

    wlog(w, "worker %d up on :%u (core %d, pool %zu)", w->id, (unsigned)w->port, w->core,
         w->pool_cap);

    for (;;) {
        /* Infinite timeout: there is no periodic work, so a timeout would
         * only wake an idle core. Shutdown arrives on wakefd instead. */
        int n = epoll_wait(w->epfd, events, MAX_EVENTS, -1);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        for (int i = 0; i < n; ++i) {
            void *ptr = events[i].data.ptr;
            if (ptr == &TAG_WAKE) {
                ev_eventfd_drain(w->wakefd);
                goto done;
            }
            if (ptr == &TAG_LISTEN) {
                worker_accept_all(w);
                continue;
            }
            worker_handle_client(w, (conn_t *)ptr, events[i].events);
        }
    }
done:
    wlog(w, "worker %d stopping (accepted=%llu closed=%llu requests=%llu)", w->id,
         (unsigned long long)atomic_load(&w->m.accepts),
         (unsigned long long)atomic_load(&w->m.closes),
         (unsigned long long)atomic_load(&w->m.requests));
    return NULL;
}

/* ---- metrics ----------------------------------------------------------- */

void workers_snapshot(worker_t *ws, int n, worker_metrics *out) {
    hdr_reset(&out->latency);
    atomic_store(&out->requests, 0);
    atomic_store(&out->bytes_in, 0);
    atomic_store(&out->bytes_out, 0);
    atomic_store(&out->accepts, 0);
    atomic_store(&out->closes, 0);
    atomic_store(&out->errors, 0);

    for (int i = 0; i < n; ++i) {
        hdr_merge(&out->latency, &ws[i].m.latency);
        bump(&out->requests, atomic_load_explicit(&ws[i].m.requests, memory_order_relaxed));
        bump(&out->bytes_in, atomic_load_explicit(&ws[i].m.bytes_in, memory_order_relaxed));
        bump(&out->bytes_out, atomic_load_explicit(&ws[i].m.bytes_out, memory_order_relaxed));
        bump(&out->accepts, atomic_load_explicit(&ws[i].m.accepts, memory_order_relaxed));
        bump(&out->closes, atomic_load_explicit(&ws[i].m.closes, memory_order_relaxed));
        bump(&out->errors, atomic_load_explicit(&ws[i].m.errors, memory_order_relaxed));
    }
}
