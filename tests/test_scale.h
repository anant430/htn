#pragma once

#include <stdlib.h>

/* Iteration counts for the stress tests.
 *
 * Native, these loops want to be large: two million ring handoffs is what
 * makes a FIFO-ordering bug show up at all. Under Valgrind every memory
 * access is instrumented and every spin iteration is real work, so the same
 * loop runs for hours instead of seconds.
 *
 * HTN_TEST_ITERS scales them down for instrumented runs. The CI Helgrind job
 * sets it; nothing else does, so an ordinary `ctest` keeps the full workload.
 */
static inline unsigned long htn_test_iters(unsigned long full) {
    const char *e = getenv("HTN_TEST_ITERS");
    if (!e || !*e)
        return full;
    unsigned long v = strtoul(e, NULL, 10);
    if (v == 0)
        return full;
    return (v < full) ? v : full;
}
