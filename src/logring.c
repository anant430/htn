#include "htn/logring.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int logring_init(logring_t *lr, size_t capacity) {
    if (spsc_init(&lr->q, capacity) < 0)
        return -1;
    lr->recs = calloc(capacity, LOGREC_SZ);
    if (!lr->recs) {
        spsc_destroy(&lr->q);
        return -1;
    }
    atomic_store_explicit(&lr->dropped, 0, memory_order_relaxed);
    return 0;
}

void logring_free(logring_t *lr) {
    spsc_destroy(&lr->q);
    free(lr->recs);
    lr->recs = NULL;
}

void logring_post(logring_t *lr, const char *fmt, ...) {
    /* Check fullness first: the slot we are about to format into is the one
     * the consumer would read next when the ring is full. */
    if (spsc_full(&lr->q)) {
        atomic_store_explicit(&lr->dropped,
                              atomic_load_explicit(&lr->dropped, memory_order_relaxed) + 1,
                              memory_order_relaxed);
        return;
    }

    char *rec = lr->recs + spsc_next_slot(&lr->q) * LOGREC_SZ;

    /* Timestamp in the producer so records stay ordered as observed, not as
     * drained. localtime_r is reentrant; no shared stdio lock is taken. */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    localtime_r(&ts.tv_sec, &tm);
    int n = (int)strftime(rec, LOGREC_SZ, "%Y-%m-%d %H:%M:%S", &tm);
    if (n < 0 || (size_t)n >= LOGREC_SZ) {
        rec[0] = '\0';
        n = 0;
    }

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(rec + n, LOGREC_SZ - (size_t)n, fmt, ap);
    va_end(ap);

    (void)spsc_push(&lr->q, rec); /* cannot fail: checked full above */
}

size_t logring_drain(logring_t *lr, FILE *out, size_t max) {
    size_t written = 0;
    void *item;
    while (written < max && spsc_peek(&lr->q, &item)) {
        fputs((const char *)item, out);
        fputc('\n', out);
        spsc_commit(&lr->q); /* only now may the producer reuse it */
        ++written;
    }
    return written;
}

uint64_t logring_dropped(const logring_t *lr) {
    return atomic_load_explicit(&lr->dropped, memory_order_relaxed);
}

/* ---- multiplexer ------------------------------------------------------- */

static void *logmux_main(void *arg) {
    logmux_t *lm = arg;
    const struct timespec idle = {.tv_sec = 0, .tv_nsec = 2 * 1000 * 1000};
    while (!atomic_load_explicit(&lm->stop, memory_order_acquire)) {
        size_t moved = 0;
        for (int i = 0; i < lm->n; ++i)
            moved += logring_drain(&lm->rings[i], lm->out, 256);
        if (moved)
            fflush(lm->out);
        else
            nanosleep(&idle, NULL); /* nothing to do; do not spin a core */
    }
    /* Final sweep so shutdown messages are not lost. */
    for (int i = 0; i < lm->n; ++i)
        while (logring_drain(&lm->rings[i], lm->out, 256)) {
        }
    fflush(lm->out);
    return NULL;
}

int logmux_start(logmux_t *lm, logring_t *rings, int n, FILE *out) {
    lm->rings = rings;
    lm->n = n;
    lm->out = out;
    lm->started = 0;
    atomic_store_explicit(&lm->stop, 0, memory_order_relaxed);
    if (pthread_create(&lm->thread, NULL, logmux_main, lm) != 0)
        return -1;
    lm->started = 1;
    return 0;
}

void logmux_stop(logmux_t *lm) {
    if (!lm->started)
        return;
    atomic_store_explicit(&lm->stop, 1, memory_order_release);
    pthread_join(lm->thread, NULL);
    lm->started = 0;
}
