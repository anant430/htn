# HTN Server — resume bullets

Every claim below maps to something in the repo you can run. Numbers are
measured on a 12-core i5-1235U with the load generator on the same host; the
full matrix is in [`bench/results.csv`](../bench/results.csv).

## Bullets

- Built a share-nothing multithreaded TCP server in C11 sustaining **200K req/s
  across 1200 concurrent connections at 7.7 µs server-side p99**, sharding
  clients by `SO_REUSEPORT` into per-core edge-triggered `epoll` loops with
  `EPOLLONESHOT` single-ownership.
- Eliminated steady-state `malloc` with a per-worker arena and an O(1) intrusive
  free list, framing an 8-byte binary protocol across arbitrary partial TCP
  reads — verified byte by byte, end to end, over real sockets.
- Designed a **wait-free SPSC ring (130M ops/s, 7.6 ns/op)** with cache-line
  separated indexes and a two-phase consumer, moving all logging off the hot
  path so no worker ever issues `write(2)` while handling requests.
- Instrumented lock-free per-worker HDR histograms merged into a Prometheus
  endpoint with Grafana dashboards and seven measurement-derived alerts;
  verified race-free under **ThreadSanitizer and Helgrind** across 41 tests in
  CI on both gcc and clang.

## Where each claim lives

| Claim | Evidence |
|---|---|
| 200K req/s at 1200 conns | `bench/results.csv`; reproduce with `scripts/bench-matrix.sh` |
| 7.7 µs server-side p99 | `htn_request_latency_seconds{quantile="0.99"}` on `/metrics` |
| `SO_REUSEPORT` per-core sharding | `src/net.c` (`net_make_reuseport_socket`), `src/worker.c` |
| Edge-triggered + `EPOLLONESHOT` | `src/worker.c` (`CLIENT_BASE`, `ep_rearm`) |
| Zero-malloc steady state | `src/pool.c`, `tests/test_pool.c` |
| Split-read-proof framing | `src/framer.c`, `tests/test_framer.c`, `test_server.c` (`/split_reads`) |
| SPSC 130M ops/s | `bench/bench_spsc.c` |
| Lock-free metrics | `src/hdr.c` (relaxed atomics, single writer), `include/htn/worker.h` |
| TSan / Helgrind clean | `.github/workflows/ci.yml`, `scripts/tsan.sh`, `scripts/helgrind.sh` |
| 41 tests, 11 suites | `tests/`, `ctest --test-dir build` |

## Honest caveats

Worth knowing before anyone asks about them in an interview:

- Benchmarks are single-host — the load generator competes with the server for
  CPU, so client-side tails are pessimistic and the ~430K req/s ceiling is
  partly the client's.
- `SO_REUSEPORT` balances by 4-tuple hash, not by load, so a worker cannot shed
  heavy long-lived connections to an idle peer.
- The workload is ping/echo, which isolates server overhead from application
  work but is not representative of a real handler.
- Percentiles carry roughly 6% error by construction of the fixed-bucket
  histogram.
