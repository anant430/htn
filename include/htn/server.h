#pragma once

#include <signal.h>

/* Single-threaded epoll event loop over one listening socket.
 * Runs until *stop_flag becomes non-zero (set it from a signal handler or
 * another thread). Returns 0 on clean shutdown, -1 on fatal setup error.
 *
 * This is the day 3/4 reference loop, kept because the unit tests and the
 * chaos harness exercise it directly. Production traffic goes through the
 * per-core workers in worker.c. */
int server_run(int lfd, volatile sig_atomic_t *stop_flag);
