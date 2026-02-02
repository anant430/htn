#include "htn/admin.h"
#include "htn/hdr.h"
#include "htn/worker.h"
#include "munit.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* ---- exposition format -------------------------------------------------- */

static MunitResult test_metrics_format(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    worker_t w;
    memset(&w, 0, sizeof w);
    hdr_reset(&w.m.latency);
    for (int i = 0; i < 100; ++i)
        hdr_record(&w.m.latency, 5000); /* 5us */
    atomic_store(&w.m.requests, 100);
    atomic_store(&w.m.bytes_in, 800);
    atomic_store(&w.m.bytes_out, 800);

    admin_t a;
    memset(&a, 0, sizeof a);
    a.workers = &w;
    a.nworkers = 1;

    char buf[8192];
    int n = admin_render_metrics(&a, buf, sizeof buf);
    munit_assert_int(n, >, 0);
    munit_assert_int(n, <, (int)sizeof buf); /* must not be truncated */

    /* Every series needs its HELP/TYPE pair or Prometheus drops the type. */
    munit_assert_not_null(strstr(buf, "# TYPE htn_requests_total counter"));
    munit_assert_not_null(strstr(buf, "htn_requests_total 100"));
    munit_assert_not_null(strstr(buf, "# TYPE htn_connections_active gauge"));
    munit_assert_not_null(strstr(buf, "quantile=\"0.99\""));
    munit_assert_not_null(strstr(buf, "htn_request_latency_seconds_count 100"));
    munit_assert_not_null(strstr(buf, "htn_build_info{version="));
    return MUNIT_OK;
}

/* Merging must be additive across workers, which is the only reason
 * per-worker histograms are safe to keep unsynchronised. */
static MunitResult test_snapshot_merges_workers(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    worker_t ws[3];
    memset(ws, 0, sizeof ws);
    for (int i = 0; i < 3; ++i) {
        hdr_reset(&ws[i].m.latency);
        for (int k = 0; k < 10; ++k)
            hdr_record(&ws[i].m.latency, 1000);
        atomic_store(&ws[i].m.requests, 10);
        atomic_store(&ws[i].m.accepts, 4);
    }
    worker_metrics m;
    workers_snapshot(ws, 3, &m);
    munit_assert_uint64(atomic_load(&m.requests), ==, 30);
    munit_assert_uint64(atomic_load(&m.accepts), ==, 12);
    munit_assert_uint64(hdr_count(&m.latency), ==, 30);
    return MUNIT_OK;
}

/* ---- live HTTP surface -------------------------------------------------- */

static uint16_t test_port(void) {
    return (uint16_t)(19100 + (getpid() % 400));
}

static char *http_get(uint16_t port, const char *path) {
    static char buf[16384];
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    munit_assert_int(fd, >=, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    munit_assert_int(connect(fd, (struct sockaddr *)&a, sizeof a), ==, 0);

    char req[256];
    int rn = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: localhost\r\n\r\n", path);
    munit_assert_int((int)write(fd, req, (size_t)rn), ==, rn);

    size_t off = 0;
    for (;;) {
        ssize_t n = read(fd, buf + off, sizeof buf - 1 - off);
        if (n <= 0)
            break;
        off += (size_t)n;
        if (off >= sizeof buf - 1)
            break;
    }
    buf[off] = '\0';
    close(fd);
    return buf;
}

static MunitResult test_http_endpoints(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    worker_t w;
    memset(&w, 0, sizeof w);
    hdr_reset(&w.m.latency);

    admin_t a;
    uint16_t port = test_port();
    munit_assert_int(admin_start(&a, port, &w, 1, NULL, 0), ==, 0);

    /* Liveness is true immediately; readiness is not, and the difference is
     * the entire reason both endpoints exist. */
    munit_assert_not_null(strstr(http_get(port, "/healthz"), "200 OK"));
    munit_assert_not_null(strstr(http_get(port, "/ready"), "503"));

    admin_set_ready(&a, 1);
    munit_assert_not_null(strstr(http_get(port, "/ready"), "200 OK"));

    char *metrics = http_get(port, "/metrics");
    munit_assert_not_null(strstr(metrics, "200 OK"));
    munit_assert_not_null(strstr(metrics, "text/plain; version=0.0.4"));
    munit_assert_not_null(strstr(metrics, "htn_uptime_seconds"));

    munit_assert_not_null(strstr(http_get(port, "/nope"), "404"));

    admin_stop(&a);
    return MUNIT_OK;
}

static MunitTest tests[] = {
    {"/metrics_format", test_metrics_format, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/snapshot_merges", test_snapshot_merges_workers, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/http_endpoints", test_http_endpoints, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
};
static const MunitSuite suite = {"/admin", tests, NULL, 1, MUNIT_SUITE_OPTION_NONE};
int main(int argc, char *argv[]) {
    return munit_suite_main(&suite, NULL, argc, argv);
}
