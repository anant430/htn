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
# Helgrind runs 20-100x slower than native, so the default set is the suites
# that actually spawn threads. Pass suite names to override.
set -euo pipefail

BUILD_DIR="${BUILD_DIR:-build-debug}"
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
    echo "== helgrind $name =="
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
