#!/usr/bin/env bash
# wrk2 against the admin HTTP surface.
#
# wrk2 speaks HTTP, and HTN's data plane is a binary protocol, so wrk2 is
# pointed at the one HTTP surface the server actually exposes: the admin
# endpoint. That is a real measurement -- it is the path Prometheus scrapes,
# and a metrics endpoint that stalls under load takes your observability
# down with it -- but it is NOT the data-plane number. Binary-protocol
# throughput comes from bench/htn_load, which applies the same
# constant-rate, coordinated-omission correction wrk2 does.
set -euo pipefail

RATE="${1:-2000}"
CONNS="${2:-50}"
DURATION="${3:-30s}"
PORT="${4:-9101}"
PATH_="${5:-/healthz}"

command -v wrk2 >/dev/null || {
    echo "wrk2 not installed. Build it:"
    echo "  git clone https://github.com/giltene/wrk2 && cd wrk2 && make"
    exit 127; }

echo "wrk2 -> http://127.0.0.1:$PORT$PATH_  rate=$RATE conns=$CONNS for $DURATION"
wrk2 -t4 -c"$CONNS" -d"$DURATION" -R"$RATE" --latency \
     "http://127.0.0.1:$PORT$PATH_"
