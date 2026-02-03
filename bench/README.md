# Benchmarks

Every number in this repo comes from `scripts/bench-matrix.sh` and lands in
[`results.csv`](results.csv). Nothing here is estimated.

## Environment

| | |
|---|---|
| CPU | 12th Gen Intel Core i5-1235U (12 logical cores) |
| Kernel | 6.18.33 (WSL2) |
| Compiler | gcc 13.3.0, `-O3 -march=native` |
| Build | `cmake -DCMAKE_BUILD_TYPE=Release` |
| Load generator | `bench/htn_load`, 10 threads, same host |

**The load generator shares the CPU with the server.** That is the single most
important caveat on this page. Client-observed tail latency includes the
client's own scheduling delay, so the millisecond-scale p99 numbers below are
pessimistic — on separate hosts they would be lower. The server-side numbers
are unaffected.

## Headline

| Metric | Measured |
|---|---|
| Sustained throughput | **200,000 req/s** at 1200 concurrent connections, 0 errors |
| Saturation point | ~430,000 req/s (latency collapses past this) |
| Server-side p99 | **7.7 µs** (event dequeue → response queued) |
| Server-side p50 | 3.1 µs |
| Client p50 @ 200K | 0.26 ms |
| SPSC ring | **130M ops/sec, 7.6 ns/op** |

## Throughput and latency, 12 workers

| Connections | Target | Achieved | Client p50 | Client p99 | Server p50 | Server p99 |
|---|---|---|---|---|---|---|
| 200  | 25,000  | 25,000  | 0.053 ms | 1.31 ms | 2.8 µs | 7.2 µs |
| 200  | 200,000 | 199,984 | 0.123 ms | 6.03 ms | 2.6 µs | 6.9 µs |
| 600  | 100,000 | 99,997  | 0.055 ms | 5.51 ms | 2.9 µs | 7.4 µs |
| 1200 | 50,000  | 49,998  | 0.055 ms | 4.72 ms | 3.2 µs | 7.4 µs |
| 1200 | 100,000 | 99,995  | 0.055 ms | 5.77 ms | 3.1 µs | 7.4 µs |
| 1200 | 200,000 | 199,993 | 0.262 ms | 8.39 ms | 3.1 µs | 7.7 µs |

Every target rate up to 200K was met to within 0.01%, with zero protocol or
I/O errors across 1.6M requests per run.

## Where it breaks

Pushed past 200K at 1200 connections:

| Workers | Target | Achieved | p99 |
|---|---|---|---|
| 4  | 200,000 | 199,957 | 80 ms |
| 4  | 300,000 | 262,859 | 2,819 ms |
| 8  | 300,000 | 299,128 | 503 ms |
| 12 | 300,000 | 299,945 | 36 ms |
| 12 | 400,000 | 393,760 | 1,812 ms |
| 12 | 600,000 | 431,385 | 4,563 ms |

Throughput plateaus near 430K req/s and latency goes vertical — the signature
of a saturated queue. Note the scaling: at 300K, four workers collapse to
2.8 s p99 while twelve hold 36 ms.

## Why two latency numbers

**Server-side** (`/metrics`, HDR histogram) measures event dequeue → response
queued. It is what the server controls, and it is the number that moves when
you change the code.

**Client-observed** (`htn_load`) measures intended send time → reply received,
which includes queueing, scheduler delay and the kernel network stack.

They differ by roughly 1000×. Both are honest; quoting only one is not.

## Coordinated omission

`htn_load` is open-loop. It holds a fixed schedule and measures latency from
when a request was *due* to be sent, not when it actually went out.

This matters more than it sounds. A closed-loop client — send, wait for the
reply, send again — automatically slows down when the server slows down, so
the queue never builds and the tail never appears. Reported p99s from such
clients can be off by orders of magnitude. The correction here is the one
[wrk2](https://github.com/giltene/wrk2) applies, for the same reason.

## Reproducing

```bash
./scripts/bench-matrix.sh                 # full matrix -> bench/results.csv
./build-release/bench_spsc                # SPSC microbenchmark
./scripts/soak.sh 4                       # 4-hour soak -> bench/soak.csv
./scripts/wrk2.sh 2000 50 30s             # wrk2 against the admin endpoint
```

Override the sweep without editing the script:

```bash
WORKERS="8 12" CONNS="1200" RATES="100000 200000" ./scripts/bench-matrix.sh
```

## A note on wrk2

`wrk2` speaks HTTP; HTN's data plane is a binary protocol. `scripts/wrk2.sh`
therefore points wrk2 at the admin endpoint — a real measurement (it is the
path Prometheus scrapes, and a metrics endpoint that stalls under load takes
your observability down with it), but not the data-plane number. Binary
protocol throughput comes from `htn_load`, which applies the same
constant-rate, coordinated-omission-corrected method wrk2 does.
