#include "htn/logring.h"
#include "munit.h"
#include "test_scale.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Drain into a temp file, then read it back: the point of the ring is that
 * the producer never touches stdio, so the assertion has to live on the
 * consumer side. */
static char *drain_to_string(logring_t *lr, size_t max, size_t *out_len) {
    static char buf[8192];
    FILE *f = tmpfile();
    munit_assert_not_null(f);
    logring_drain(lr, f, max);
    fflush(f);
    rewind(f);
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = '\0';
    fclose(f);
    *out_len = n;
    return buf;
}

static MunitResult test_post_and_drain(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    logring_t lr;
    munit_assert_int(logring_init(&lr, 8), ==, 0);

    logring_post(&lr, "worker %d up", 3);
    logring_post(&lr, "worker %d down", 3);

    size_t len = 0;
    char *s = drain_to_string(&lr, 16, &len);
    munit_assert_size(len, >, 0);
    munit_assert_not_null(strstr(s, "worker 3 up"));
    munit_assert_not_null(strstr(s, "worker 3 down"));
    munit_assert_uint64(logring_dropped(&lr), ==, 0);

    logring_free(&lr);
    return MUNIT_OK;
}

/* A full ring must drop, not block and not corrupt the records already
 * queued: losing a log line is the deliberate trade for never stalling a
 * worker. */
static MunitResult test_drops_when_full(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    logring_t lr;
    munit_assert_int(logring_init(&lr, 4), ==, 0);

    for (int i = 0; i < 10; ++i)
        logring_post(&lr, "record %d", i);
    munit_assert_uint64(logring_dropped(&lr), ==, 6);

    size_t len = 0;
    char *s = drain_to_string(&lr, 64, &len);
    /* The four that fit are the four oldest, still intact and in order. */
    munit_assert_not_null(strstr(s, "record 0"));
    munit_assert_not_null(strstr(s, "record 3"));
    munit_assert_null(strstr(s, "record 4"));

    logring_free(&lr);
    return MUNIT_OK;
}

static MunitResult test_truncates_long_records(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    logring_t lr;
    munit_assert_int(logring_init(&lr, 4), ==, 0);

    char big[1024];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    logring_post(&lr, "%s", big); /* must not overrun the slot */

    size_t len = 0;
    char *s = drain_to_string(&lr, 4, &len);
    munit_assert_size(len, <=, LOGREC_SZ + 1); /* record + newline */
    munit_assert_not_null(strchr(s, 'x'));

    logring_free(&lr);
    return MUNIT_OK;
}

#define PRODUCED_FULL 200000ul
static unsigned long g_produced;
static logring_t g_lr;

static void *producer(void *arg) {
    (void)arg;
    for (unsigned long i = 0; i < g_produced; ++i)
        logring_post(&g_lr, "n=%lu", i);
    return NULL;
}

/* One producer, one consumer, concurrently: written + dropped must account
 * for every record, which is the invariant TSan alone cannot check. */
static MunitResult test_concurrent_accounting(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    g_produced = htn_test_iters(PRODUCED_FULL);
    munit_assert_int(logring_init(&g_lr, 1024), ==, 0);

    FILE *sink = fopen("/dev/null", "w");
    munit_assert_not_null(sink);

    pthread_t th;
    pthread_create(&th, NULL, producer, NULL);

    uint64_t written = 0;
    for (;;) {
        written += logring_drain(&g_lr, sink, 512);
        if (written + logring_dropped(&g_lr) >= g_produced)
            break;
    }
    pthread_join(th, NULL);
    written += logring_drain(&g_lr, sink, g_produced);

    munit_assert_uint64(written + logring_dropped(&g_lr), ==, g_produced);
    fclose(sink);
    logring_free(&g_lr);
    return MUNIT_OK;
}

static MunitTest tests[] = {
    {"/post_and_drain", test_post_and_drain, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/drops_when_full", test_drops_when_full, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/truncates_long", test_truncates_long_records, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/concurrent_accounting", test_concurrent_accounting, NULL, NULL, MUNIT_TEST_OPTION_NONE,
     NULL},
    {NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
};
static const MunitSuite suite = {"/logring", tests, NULL, 1, MUNIT_SUITE_OPTION_NONE};
int main(int argc, char *argv[]) {
    return munit_suite_main(&suite, NULL, argc, argv);
}
