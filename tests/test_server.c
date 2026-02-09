/* End-to-end tests for the real worker data path: kernel sockets, epoll,
 * the connection pool and the framer, driven by real clients. The unit
 * suites prove each piece in isolation; this one proves they are wired
 * together, which is exactly the class of bug isolation testing misses. */

#include "htn/proto.h"
#include "htn/worker.h"
#include "munit.h"
#include "test_scale.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define NWORKERS 4
#define POOL_CAP 256

typedef struct {
    worker_t ws[NWORKERS];
    uint16_t port;
} srv_t;

static uint16_t pick_port(int slot) {
    /* Spread by pid so parallel ctest runs on one host do not collide. */
    return (uint16_t)(20000 + (getpid() % 300) * 16 + slot);
}

static void srv_start(srv_t *s, int slot) {
    s->port = pick_port(slot);
    for (int i = 0; i < NWORKERS; ++i) {
        /* core = -1: CI containers often restrict CPU affinity, and pinning
         * is not what this test is about. */
        munit_assert_int(worker_init(&s->ws[i], i, s->port, POOL_CAP, -1, NULL), ==, 0);
    }
    for (int i = 0; i < NWORKERS; ++i)
        munit_assert_int(pthread_create(&s->ws[i].thread, NULL, worker_main, &s->ws[i]), ==, 0);
}

static void srv_stop(srv_t *s) {
    for (int i = 0; i < NWORKERS; ++i)
        worker_stop(&s->ws[i]);
    for (int i = 0; i < NWORKERS; ++i)
        pthread_join(s->ws[i].thread, NULL);
    for (int i = 0; i < NWORKERS; ++i)
        worker_destroy(&s->ws[i]);
}

/* Closing a socket client-side and the worker reaping it are asynchronous.
 * Polling for the expected state with a deadline tests the invariant ("no
 * slot is leaked") without also testing how fast the scheduler happens to be
 * today -- which is what a bare sleep would do, and what makes such tests
 * flake under a sanitizer. */
static size_t srv_live_conns(const srv_t *s) {
    size_t live = 0;
    for (int i = 0; i < NWORKERS; ++i)
        live += pool_in_use(&s->ws[i].pool);
    return live;
}

static size_t wait_for_drain(const srv_t *s, int timeout_ms) {
    size_t live = srv_live_conns(s);
    for (int waited = 0; live && waited < timeout_ms; waited += 10) {
        struct timespec ts = {.tv_nsec = 10 * 1000 * 1000};
        nanosleep(&ts, NULL);
        live = srv_live_conns(s);
    }
    return live;
}

static uint64_t srv_requests(const srv_t *s) {
    uint64_t n = 0;
    for (int i = 0; i < NWORKERS; ++i)
        n += atomic_load(&s->ws[i].m.requests);
    return n;
}

/* ---- client helpers ----------------------------------------------------- */

static int dial(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    munit_assert_int(fd, >=, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    munit_assert_int(connect(fd, (struct sockaddr *)&a, sizeof a), ==, 0);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    /* Never let a server bug turn into a hung test run. */
    struct timeval tv = {.tv_sec = 5, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    return fd;
}

static void send_all(int fd, const void *buf, size_t n) {
    const uint8_t *p = buf;
    while (n) {
        ssize_t w = write(fd, p, n);
        munit_assert_int((int)w, >, 0);
        p += w;
        n -= (size_t)w;
    }
}

/* Returns bytes read; 0 means the peer closed. */
static size_t recv_exact(int fd, void *buf, size_t n) {
    uint8_t *p = buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, p + got, n - got);
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    return got;
}

static size_t build(uint8_t *out, uint8_t type, const char *payload) {
    uint32_t len = payload ? (uint32_t)strlen(payload) : 0;
    htn_header_t h = {HTN_MAGIC, HTN_VERSION, type, len};
    htn_header_encode(&h, out);
    if (len)
        memcpy(out + HTN_HDR_SIZE, payload, len);
    return HTN_HDR_SIZE + len;
}

/* ---- tests -------------------------------------------------------------- */

static MunitResult test_ping_pong(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    srv_t s;
    srv_start(&s, 0);

    int fd = dial(s.port);
    uint8_t req[HTN_HDR_SIZE], rsp[HTN_HDR_SIZE];
    size_t n = build(req, HTN_PING, NULL);
    send_all(fd, req, n);

    munit_assert_size(recv_exact(fd, rsp, HTN_HDR_SIZE), ==, HTN_HDR_SIZE);
    htn_header_t h;
    munit_assert_int(htn_header_decode(rsp, &h), ==, 0);
    munit_assert_uint8(h.type, ==, HTN_PONG);
    munit_assert_uint32(h.payload_len, ==, 0);

    close(fd);
    srv_stop(&s);
    return MUNIT_OK;
}

static MunitResult test_echo_payload(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    srv_t s;
    srv_start(&s, 1);

    int fd = dial(s.port);
    const char *msg = "the quick brown fox";
    uint8_t req[128], rsp[128];
    size_t n = build(req, HTN_ECHO, msg);
    send_all(fd, req, n);

    munit_assert_size(recv_exact(fd, rsp, n), ==, n);
    htn_header_t h;
    munit_assert_int(htn_header_decode(rsp, &h), ==, 0);
    munit_assert_uint8(h.type, ==, HTN_ECHO);
    munit_assert_uint32(h.payload_len, ==, (uint32_t)strlen(msg));
    munit_assert_memory_equal(strlen(msg), rsp + HTN_HDR_SIZE, msg);

    close(fd);
    srv_stop(&s);
    return MUNIT_OK;
}

/* One byte per write: the framer must hold partial header and partial
 * payload across an arbitrary number of edge-triggered wakeups. */
static MunitResult test_split_reads(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    srv_t s;
    srv_start(&s, 2);

    int fd = dial(s.port);
    const char *msg = "dribbled-one-byte-at-a-time";
    uint8_t req[128], rsp[128];
    size_t n = build(req, HTN_ECHO, msg);
    for (size_t i = 0; i < n; ++i) {
        send_all(fd, req + i, 1);
        struct timespec ts = {.tv_nsec = 300000}; /* 0.3ms */
        nanosleep(&ts, NULL);
    }

    munit_assert_size(recv_exact(fd, rsp, n), ==, n);
    munit_assert_memory_equal(strlen(msg), rsp + HTN_HDR_SIZE, msg);

    close(fd);
    srv_stop(&s);
    return MUNIT_OK;
}

/* Three frames in a single write must all be answered, in order, from one
 * wakeup: the handler has to keep draining rather than parse one and stop. */
static MunitResult test_pipelined(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    srv_t s;
    srv_start(&s, 3);

    int fd = dial(s.port);
    uint8_t req[256];
    size_t n = 0;
    n += build(req + n, HTN_ECHO, "one");
    n += build(req + n, HTN_PING, NULL);
    n += build(req + n, HTN_ECHO, "three");
    send_all(fd, req, n);

    uint8_t rsp[256];
    size_t want = (HTN_HDR_SIZE + 3) + HTN_HDR_SIZE + (HTN_HDR_SIZE + 5);
    munit_assert_size(recv_exact(fd, rsp, want), ==, want);

    htn_header_t h;
    munit_assert_int(htn_header_decode(rsp, &h), ==, 0);
    munit_assert_uint8(h.type, ==, HTN_ECHO);
    munit_assert_memory_equal(3, rsp + HTN_HDR_SIZE, "one");

    munit_assert_int(htn_header_decode(rsp + HTN_HDR_SIZE + 3, &h), ==, 0);
    munit_assert_uint8(h.type, ==, HTN_PONG);

    munit_assert_int(htn_header_decode(rsp + 2 * HTN_HDR_SIZE + 3, &h), ==, 0);
    munit_assert_uint8(h.type, ==, HTN_ECHO);
    munit_assert_memory_equal(5, rsp + 3 * HTN_HDR_SIZE + 3, "three");

    close(fd);
    srv_stop(&s);
    return MUNIT_OK;
}

/* A garbage header must produce an ERROR frame and a close, not a crash and
 * not a silently leaked connection slot. */
static MunitResult test_bad_magic_is_rejected(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    srv_t s;
    srv_start(&s, 4);

    int fd = dial(s.port);
    uint8_t bad[HTN_HDR_SIZE] = {0xDE, 0xAD, 1, HTN_ECHO, 0, 0, 0, 0};
    send_all(fd, bad, sizeof bad);

    uint8_t rsp[HTN_HDR_SIZE];
    size_t got = recv_exact(fd, rsp, HTN_HDR_SIZE);
    if (got == HTN_HDR_SIZE) {
        htn_header_t h;
        munit_assert_int(htn_header_decode(rsp, &h), ==, 0);
        munit_assert_uint8(h.type, ==, HTN_ERROR);
    }
    /* Either way the server must hang up. */
    uint8_t tail[8];
    munit_assert_size(recv_exact(fd, tail, sizeof tail), ==, 0);

    close(fd);
    srv_stop(&s);
    return MUNIT_OK;
}

/* An unknown frame type is a protocol violation too. */
static MunitResult test_unknown_type_is_rejected(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    srv_t s;
    srv_start(&s, 5);

    int fd = dial(s.port);
    uint8_t req[HTN_HDR_SIZE];
    build(req, 42, NULL);
    send_all(fd, req, HTN_HDR_SIZE);

    uint8_t rsp[HTN_HDR_SIZE];
    if (recv_exact(fd, rsp, HTN_HDR_SIZE) == HTN_HDR_SIZE) {
        htn_header_t h;
        munit_assert_int(htn_header_decode(rsp, &h), ==, 0);
        munit_assert_uint8(h.type, ==, HTN_ERROR);
    }
    close(fd);
    srv_stop(&s);
    return MUNIT_OK;
}

/* Many concurrent connections across every worker: SO_REUSEPORT sharding,
 * the per-worker pools and the accept loop under real fan-out. */
#define CLIENTS_FULL 64ul
#define PER_CLIENT_FULL 25ul
static unsigned long g_clients, g_per_client;

typedef struct {
    uint16_t port;
    int ok;
} cl_arg;

static void *client_thread(void *arg) {
    cl_arg *ca = arg;
    int fd = dial(ca->port);
    uint8_t req[HTN_HDR_SIZE], rsp[HTN_HDR_SIZE];
    build(req, HTN_PING, NULL);
    for (unsigned long i = 0; i < g_per_client; ++i) {
        send_all(fd, req, HTN_HDR_SIZE);
        if (recv_exact(fd, rsp, HTN_HDR_SIZE) != HTN_HDR_SIZE) {
            close(fd);
            return NULL;
        }
        htn_header_t h;
        if (htn_header_decode(rsp, &h) < 0 || h.type != HTN_PONG) {
            close(fd);
            return NULL;
        }
    }
    ca->ok = 1;
    close(fd);
    return NULL;
}

static MunitResult test_many_clients(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    srv_t s;
    g_clients = htn_test_iters(CLIENTS_FULL);
    g_per_client = htn_test_iters(PER_CLIENT_FULL);
    srv_start(&s, 6);

    pthread_t th[CLIENTS_FULL];
    cl_arg args[CLIENTS_FULL];
    for (unsigned long i = 0; i < g_clients; ++i) {
        args[i].port = s.port;
        args[i].ok = 0;
        pthread_create(&th[i], NULL, client_thread, &args[i]);
    }
    unsigned long ok = 0;
    for (unsigned long i = 0; i < g_clients; ++i) {
        pthread_join(th[i], NULL);
        ok += (unsigned long)args[i].ok;
    }
    munit_assert_ulong(ok, ==, g_clients);

    /* Every request the clients saw answered is one the workers counted. */
    munit_assert_uint64(srv_requests(&s), ==, (uint64_t)g_clients * g_per_client);

    /* And every connection was returned to its pool, not leaked. */
    munit_assert_size(wait_for_drain(&s, 5000), ==, 0);

    srv_stop(&s);
    return MUNIT_OK;
}

/* A client that disappears without a FIN must not strand a pool slot. */
static MunitResult test_abrupt_disconnect(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    srv_t s;
    srv_start(&s, 7);

    for (int i = 0; i < 32; ++i) {
        int fd = dial(s.port);
        struct linger lg = {.l_onoff = 1, .l_linger = 0}; /* close() -> RST */
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
        uint8_t req[HTN_HDR_SIZE];
        build(req, HTN_PING, NULL);
        send_all(fd, req, HTN_HDR_SIZE);
        close(fd);
    }

    munit_assert_size(wait_for_drain(&s, 5000), ==, 0);

    srv_stop(&s);
    return MUNIT_OK;
}

static MunitTest tests[] = {
    {"/ping_pong", test_ping_pong, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/echo_payload", test_echo_payload, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/split_reads", test_split_reads, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/pipelined", test_pipelined, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/bad_magic", test_bad_magic_is_rejected, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/unknown_type", test_unknown_type_is_rejected, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/many_clients", test_many_clients, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/abrupt_disconnect", test_abrupt_disconnect, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
};
static const MunitSuite suite = {"/server", tests, NULL, 1, MUNIT_SUITE_OPTION_NONE};
int main(int argc, char *argv[]) {
    return munit_suite_main(&suite, NULL, argc, argv);
}
