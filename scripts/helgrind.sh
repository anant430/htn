#!/usr/bin/env bash
# Helgrind (Valgrind's race detector) over the concurrency-bearing suites.
#
# Why both Helgrind and TSan: they disagree by design. TSan instruments at
# compile time and reasons about the C11 memory model, so it understands
# relaxed atomics and reports real happens-before violations. Helgrind works
# on the binary and models pthreads lock order, so it catches what TSan
# cannot -- misused pthread APIs, lock-order inversion -- but, not modelling
# relaxed atomics, it flags the lock-free ring as a race. That one is
# expected and suppressed; anything else is not.
#
# Helgrind runs 20-100x slower than native, and the stress suites spin on
# millions of ring handoffs: left at their native sizes test_spsc alone ran
# for three hours in CI. HTN_TEST_ITERS caps those loops for instrumented
# runs (see tests/test_scale.h); an ordinary ctest keeps the full workload.
set -euo pipefail

BUILD_DIR="${BUILD_DIR:-build-debug}"
export HTN_TEST_ITERS="${HTN_TEST_ITERS:-20000}"
# test_server is deliberately excluded: its assertions read worker counters
# from the main thread while the workers are still running. That is correct
# lock-free behaviour, but Helgrind cannot distinguish it from a bug, and
# suppressing it would mean whitelisting the test's own assertions.
# ThreadSanitizer covers that path and reports it clean. Pass the name
# explicitly if you want to run it anyway.
DEFAULT_SUITES="test_spsc test_logring test_hdr test_pool test_admin test_events"
SUITES="${*:-$DEFAULT_SUITES}"

command -v valgrind >/dev/null || {
    echo "valgrind not installed: apt-get install -y valgrind"; exit 127; }

[ -d "$BUILD_DIR" ] || ./scripts/build.sh Debug

SUPP="$(cd "$(dirname "$0")/.." && pwd)/deploy/helgrind.supp"
status=0

for name in $SUITES; do
    bin="$BUILD_DIR/tests/$name"
    [ -x "$bin" ] || { echo "skip $name (not built)"; continue; }
    echo "== helgrind $name (HTN_TEST_ITERS=$HTN_TEST_ITERS) =="
    if valgrind --tool=helgrind \
                --error-exitcode=99 \
                --suppressions="$SUPP" \
                --quiet \
                "$bin" --no-fork >/dev/null; then
        echo "OK   $name"
    else
        echo "RACE $name"
        status=1
    fi
done

[ $status -eq 0 ] && echo "OK: helgrind clean"
exit $status
