#!/usr/bin/env bash
# Long-running soak: steady load, sampling RSS and open descriptors.
#
# The point is not throughput. It is the shape of the two curves: a
# zero-malloc steady state should hold RSS flat for hours, and a correct
# close path should hold the descriptor count flat. A slope in either is the
# leak that a 30-second benchmark will never show you.
set -euo pipefail

HOURS="${1:-4}"
CONNS="${2:-400}"
RATE="${3:-50000}"
OUT="${OUT:-bench/soak.csv}"

cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build-release --target htn htn_load >/dev/null
ulimit -n 65535 2>/dev/null || true

./build-release/htn "$(nproc)" --pool 4096 >/tmp/htn-soak.log 2>&1 &
PID=$!
sleep 1
trap 'kill -INT $PID 2>/dev/null || true' EXIT

end=$(( $(date +%s) + HOURS * 3600 ))
echo "ts,elapsed_s,rss_kb,open_fds,requests,active_conns" > "$OUT"

( while [ "$(date +%s)" -lt "$end" ]; do
    ./build-release/htn_load 127.0.0.1 9100 "$CONNS" "$RATE" 60 8 >/dev/null 2>&1
  done ) &
LOAD=$!

start=$(date +%s)
while [ "$(date +%s)" -lt "$end" ]; do
    RSS=$(awk '/VmRSS/{print $2}' /proc/"$PID"/status 2>/dev/null || echo 0)
    FDS=$(ls /proc/"$PID"/fd 2>/dev/null | wc -l)
    M=$(curl -s localhost:9101/metrics || true)
    REQ=$(echo "$M" | awk '/^htn_requests_total /{print $2}')
    ACT=$(echo "$M" | awk '/^htn_connections_active /{print $2}')
    echo "$(date +%s),$(( $(date +%s) - start )),$RSS,$FDS,${REQ:-0},${ACT:-0}" >> "$OUT"
    sleep 30
done

kill $LOAD 2>/dev/null || true
echo "soak done -> $OUT"
