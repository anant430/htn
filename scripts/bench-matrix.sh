#!/usr/bin/env bash
# Reproduce bench/results.csv.
#
# The server is restarted for every data point so the server-side histogram
# in /metrics describes that run alone rather than a running aggregate.
set -euo pipefail

cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build-release --target htn htn_load >/dev/null
ulimit -n 65535 2>/dev/null || true

WORKERS="${WORKERS:-4 8 12}"
CONNS="${CONNS:-200 600 1200}"
RATES="${RATES:-25000 50000 100000 150000 200000}"
SECONDS_PER_RUN="${SECONDS_PER_RUN:-8}"
OUT="${OUT:-bench/results.csv}"

{
echo "workers,conns,target_rps,achieved_rps,client_p50_ms,client_p90_ms,client_p99_ms,client_p999_ms,client_max_ms,server_p50_us,server_p99_us,server_p999_us,server_requests,server_errors"
for W in $WORKERS; do
  for C in $CONNS; do
    for R in $RATES; do
      ./build-release/htn "$W" --pool 4096 >/dev/null 2>&1 &
      SRV=$!
      sleep 0.6
      O=$(./build-release/htn_load 127.0.0.1 9100 "$C" "$R" "$SECONDS_PER_RUN" 10)
      M=$(curl -s localhost:9101/metrics)
      kill -INT $SRV; wait $SRV 2>/dev/null || true

      ACH=$(echo "$O"  | sed -n 's/.*achieved=\([0-9.]*\) RPS.*/\1/p')
      P50=$(echo "$O"  | sed -n 's/.*p50=\([0-9.]*\)ms.*/\1/p')
      P90=$(echo "$O"  | sed -n 's/.*p90=\([0-9.]*\)ms.*/\1/p')
      P99=$(echo "$O"  | sed -n 's/.*p99=\([0-9.]*\)ms.*/\1/p')
      P999=$(echo "$O" | sed -n 's/.*p99.9=\([0-9.]*\)ms.*/\1/p')
      MAX=$(echo "$O"  | sed -n 's/.*max=\([0-9.]*\)ms.*/\1/p')

      s50=$(echo  "$M" | awk '/quantile="0.5"/   {printf "%.1f", $2*1e6}')
      s99=$(echo  "$M" | awk '/quantile="0.99"}/ {printf "%.1f", $2*1e6}')
      s999=$(echo "$M" | awk '/quantile="0.999"/ {printf "%.1f", $2*1e6}')
      sreq=$(echo "$M" | awk '/^htn_requests_total /{print $2}')
      serr=$(echo "$M" | awk '/^htn_errors_total /{print $2}')

      echo "$W,$C,$R,$ACH,$P50,$P90,$P99,$P999,$MAX,$s50,$s99,$s999,$sreq,$serr"
    done
  done
done
} | tee "$OUT"

echo "wrote $OUT"
