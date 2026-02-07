#!/usr/bin/env bash
# CPU flamegraph of the server under load.
#
# Sampling an idle server tells you nothing, so this drives real traffic for
# the duration of the profile. Frame pointers are kept (-fno-omit-frame-pointer)
# because without them perf's stack walk on an -O3 build is mostly garbage.
set -euo pipefail

WORKERS="${1:-4}"
CONNS="${2:-600}"
RATE="${3:-100000}"
SECS="${4:-20}"
OUT="${OUT:-perf-flamegraph.svg}"

command -v perf >/dev/null || {
    echo "perf not installed: apt-get install -y linux-tools-common linux-tools-\$(uname -r)"
    exit 127; }

FG="${FLAMEGRAPH_DIR:-$HOME/FlameGraph}"
[ -x "$FG/stackcollapse-perf.pl" ] || {
    echo "FlameGraph scripts not found in $FG."
    echo "  git clone https://github.com/brendangregg/FlameGraph ~/FlameGraph"
    echo "  or set FLAMEGRAPH_DIR"
    exit 127; }

cmake -S . -B build-perf -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_FLAGS_RELEASE="-O3 -g -fno-omit-frame-pointer" >/dev/null
cmake --build build-perf --target htn htn_load >/dev/null

./build-perf/htn "$WORKERS" --pool 4096 >/dev/null 2>&1 &
SRV=$!
trap 'kill -INT $SRV 2>/dev/null || true' EXIT
sleep 0.7

echo "profiling $SECS s at $RATE req/s over $CONNS connections..."
./build-perf/htn_load 127.0.0.1 9100 "$CONNS" "$RATE" "$SECS" 10 &
LOAD=$!

perf record -F 997 -g --call-graph fp -p "$SRV" -o /tmp/htn-perf.data -- sleep "$SECS"
wait $LOAD

perf script -i /tmp/htn-perf.data \
  | "$FG/stackcollapse-perf.pl" \
  | "$FG/flamegraph.pl" --title "HTN ${WORKERS}w ${CONNS}c @ ${RATE} req/s" \
  > "$OUT"

echo "wrote $OUT"
