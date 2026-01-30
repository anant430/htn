#pragma once

#include "htn/framer.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Per-connection I/O buffer size. Must leave room for at least one full
 * response frame (HTN_HDR_SIZE + HTN_MAX_PAYLOAD) so the write path can
 * always make progress without a partial-frame special case. */
#define CONN_BUF_SZ 16384u

_Static_assert(CONN_BUF_SZ >= HTN_HDR_SIZE + HTN_MAX_PAYLOAD,
               "tx buffer must hold one maximum-size frame");

typedef enum { CONN_READING, CONN_WRITING, CONN_CLOSING } conn_state_t;

typedef struct conn {
    struct conn *next; /* intrusive free-list link (free slots) */
    bool in_use;
    int fd;
    conn_state_t state;
    uint32_t rx_len; /* valid bytes in rx_buf */
    uint32_t tx_off; /* bytes of tx_buf already written */
    uint32_t tx_len; /* bytes queued in tx_buf */
    framer_t fr;
    uint8_t rx_buf[CONN_BUF_SZ];
    uint8_t tx_buf[CONN_BUF_SZ];
} conn_t;

/* Heap-allocated connection (day 3/4 single-threaded path and unit tests).
 * The multithreaded server uses conn_pool_t instead — see pool.h. */
conn_t *conn_new(int fd);
void conn_free(conn_t *c);
