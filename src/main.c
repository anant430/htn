#include "htn/admin.h"
#include "htn/events.h"
#include "htn/log.h"
#include "htn/logring.h"
#include "htn/version.h"
#include "htn/worker.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <unistd.h>

#define DEFAULT_PORT 9100
#define DEFAULT_ADMIN_PORT 9101
#define DEFAULT_POOL_CAP 1024
#define LOG_RING_SLOTS 1024 /* per worker; power of two */

static void usage(const char *argv0) {
    fprintf(stderr,
            "htn %s - multithreaded epoll TCP server\n"
            "\n"
            "usage: %s [workers] [options]\n"
            "\n"
            "  workers                number of worker threads (default: online CPUs)\n"
            "  --port N               binary protocol port      (default: %d)\n"
            "  --admin-port N         admin/metrics port        (default: %d)\n"
            "  --pool N               connections per worker    (default: %d)\n"
            "  --no-pin               do not pin workers to cores\n"
            "  --version              print version and exit\n"
            "  --help                 this message\n",
            HTN_VERSION_STRING, argv0, DEFAULT_PORT, DEFAULT_ADMIN_PORT, DEFAULT_POOL_CAP);
}

static int parse_int(const char *s, int lo, int hi, int fallback) {
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || !end || *end || v < lo || v > hi)
        return fallback;
    return (int)v;
}

int main(int argc, char **argv) {
    /* A peer that vanishes mid-write must surface as EPIPE on the syscall,
     * not as a signal that kills the process. */
    signal(SIGPIPE, SIG_IGN);

    int ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu < 1)
        ncpu = 1;
    int nworkers = ncpu;
    int port = DEFAULT_PORT;
    int aport = DEFAULT_ADMIN_PORT;
    int pool_cap = DEFAULT_POOL_CAP;
    int pin = 1;

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0) {
            usage(argv[0]);
            return 0;
        }
        if (strcmp(arg, "--version") == 0) {
            printf("htn %s\n", HTN_VERSION_STRING);
            return 0;
        }
        if (strcmp(arg, "--no-pin") == 0) {
            pin = 0;
            continue;
        }
        if (strcmp(arg, "--port") == 0 && i + 1 < argc) {
            port = parse_int(argv[++i], 1, 65535, DEFAULT_PORT);
            continue;
        }
        if (strcmp(arg, "--admin-port") == 0 && i + 1 < argc) {
            aport = parse_int(argv[++i], 1, 65535, DEFAULT_ADMIN_PORT);
            continue;
        }
        if (strcmp(arg, "--pool") == 0 && i + 1 < argc) {
            pool_cap = parse_int(argv[++i], 1, 1 << 20, DEFAULT_POOL_CAP);
            continue;
        }
        if (arg[0] != '-') {
            nworkers = parse_int(arg, 1, 4096, ncpu);
            continue;
        }
        usage(argv[0]);
        return 2;
    }

    /* Block SIGINT/SIGTERM in the main thread *before* spawning workers so
     * the mask is inherited: signals then arrive only on this signalfd, and
     * no worker is ever interrupted mid-syscall. */
    int sfd = ev_make_signalfd();
    if (sfd < 0) {
        log_error("signalfd: %s", strerror(errno));
        return 1;
    }

    /* One log ring per worker keeps the logger single-producer per ring. */
    logring_t *rings = calloc((size_t)nworkers, sizeof *rings);
    worker_t *ws = calloc((size_t)nworkers, sizeof *ws);
    if (!rings || !ws) {
        log_error("out of memory");
        return 1;
    }

    for (int i = 0; i < nworkers; ++i) {
        if (logring_init(&rings[i], LOG_RING_SLOTS) < 0) {
            log_error("logring_init %d failed", i);
            return 1;
        }
    }

    logmux_t mux;
    if (logmux_start(&mux, rings, nworkers, stdout) < 0) {
        log_error("logmux_start failed");
        return 1;
    }

    for (int i = 0; i < nworkers; ++i) {
        int core = pin ? (i % ncpu) : -1;
        if (worker_init(&ws[i], i, (uint16_t)port, (size_t)pool_cap, core, &rings[i]) < 0) {
            log_error("worker_init %d: %s", i, strerror(errno));
            return 1;
        }
    }

    admin_t admin;
    if (admin_start(&admin, (uint16_t)aport, ws, nworkers, rings, nworkers) < 0) {
        log_error("admin_start: %s", strerror(errno));
        return 1;
    }

    for (int i = 0; i < nworkers; ++i) {
        if (pthread_create(&ws[i].thread, NULL, worker_main, &ws[i]) != 0) {
            log_error("pthread_create worker %d failed", i);
            return 1;
        }
    }

    /* Only now is the server actually able to serve: /ready flips last so a
     * load balancer never routes traffic at a half-built process. */
    admin_set_ready(&admin, 1);
    log_info("htn %s listening on :%d (%d workers, pool %d/worker, admin :%d, pin=%s)",
             HTN_VERSION_STRING, port, nworkers, pool_cap, aport, pin ? "on" : "off");

    /* Park until SIGINT/SIGTERM lands on the signalfd. No polling, no timer:
     * the main thread consumes zero CPU while the workers run. */
    int epfd = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event se = {.events = EPOLLIN, .data = {.fd = sfd}};
    epoll_ctl(epfd, EPOLL_CTL_ADD, sfd, &se);
    struct epoll_event ev;
    while (epoll_wait(epfd, &ev, 1, -1) < 0 && errno == EINTR) {
    }
    log_info("signal received, draining");

    admin_set_ready(&admin, 0); /* fail readiness before we tear down */
    for (int i = 0; i < nworkers; ++i)
        worker_stop(&ws[i]);
    for (int i = 0; i < nworkers; ++i)
        pthread_join(ws[i].thread, NULL);
    for (int i = 0; i < nworkers; ++i)
        worker_destroy(&ws[i]);
    admin_stop(&admin);
    logmux_stop(&mux); /* flushes whatever is still queued */
    for (int i = 0; i < nworkers; ++i)
        logring_free(&rings[i]);

    close(epfd);
    close(sfd);
    free(ws);
    free(rings);
    log_info("htn shutdown clean");
    return 0;
}
