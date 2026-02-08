# Changelog

All notable changes to this project. Format loosely follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## v1.1.0

Completed the multithreaded path. Days 8 to 11 had shipped their source files but
were never wired into the build, so everything after day 7 was unreachable: the
per-worker accept and data path did not exist, the admin server was never
started, and `CMakeLists.txt` still compiled three files. This release makes the
whole thing real, and verifies it.

### Added
- **Per-worker data path** (`worker_accept_all`, `worker_handle_client`):
  `accept4` drain loop, edge-triggered + `EPOLLONESHOT` client handling,
  framer-driven `PING`/`ECHO` responses, protocol-violation close, partial-write
  handling with `EPOLLOUT` re-arm.
- **Async logging over the SPSC ring** (`src/logring.c`): per-worker
  single-producer ring with preallocated slots and one drain thread, so no
  worker ever calls `write(2)` on the hot path. Drops and counts under
  back-pressure rather than blocking.
- **Two-phase SPSC consumer** (`spsc_peek` / `spsc_commit`): holds a slot until
  the consumer has finished reading through the pointer, which a single `pop`
  cannot do safely.
- **`tests/test_server.c`**: an end-to-end suite through real sockets: ping/pong,
  echo, one-byte-at-a-time splits, pipelining, bad magic, unknown type, 64
  concurrent clients across 4 workers, abrupt RST, all asserting no pool slots
  leak.
- **`tests/test_proto.c`**, **`tests/test_logring.c`**; `test_admin.c` extended
  to cover the live HTTP surface.
- **CPU pinning** wired into worker startup (`--no-pin` to disable).
- **Admin server started by `main`**. `/metrics`, `/healthz`, `/ready` were
  implemented but never running. `/ready` now flips last on startup and first on
  shutdown.
- **New metrics**: `htn_connections_active`, `htn_errors_total`,
  `htn_log_records_dropped_total`, `htn_uptime_seconds`, `htn_workers`,
  `htn_build_info`, `htn_request_latency_seconds_max`, and a p90 quantile.
- **CLI**: `--port`, `--admin-port`, `--pool`, `--no-pin`, `--version`, `--help`.
- **Helgrind** (`scripts/helgrind.sh` plus suppressions) and a dedicated
  **TSan** runner (`scripts/tsan.sh`) that works around the ASLR/shadow-mapping
  conflict on modern kernels.
- **`Tsan` build type**, `HTN_NATIVE` / `HTN_BUILD_TESTS` / `HTN_BUILD_BENCH`
  options, and a hard failure on non-Linux platforms.
- **CI**: TSan, Helgrind, a release smoke test that drives real traffic and
  asserts the metrics agree, a Docker image build with health check, and a
  clang-format check.
- **Docs**: `docs/architecture.md`, `docs/protocol.md`, `bench/README.md`,
  `LICENSE`, and a rewritten `README.md`.
- **`deploy/prometheus/rules.yml`**: seven alerts with thresholds derived from
  measured behaviour, including a connection-leak rule on the derivative of
  active connections.

### Changed
- **`bench/htn_load.c` rewritten** as an epoll-multiplexed, open-loop,
  coordinated-omission-corrected generator. The previous version spawned one
  thread per connection and saturated the client before the server.
- **Metrics are now relaxed atomics** (`hdr_t` counters and `worker_metrics`).
  Single writer per counter means a relaxed load/store pair is still a correct
  increment, but it is now well-defined under the C11 memory model and clean
  under ThreadSanitizer.
- **`HTN_MAX_PAYLOAD` 64 KiB to 8 KiB**, `CONN_BUF_SZ` 64 KiB to 16 KiB. The old
  sizes made `conn_t` roughly 192 KB, so the default pool reserved about 1.5 GB
  of address space per worker.
- **Default pool capacity** 8192 to 1024 per worker, configurable.
- **Admin thread** polls before `accept`, so shutdown is honoured within 200 ms
  instead of blocking until the next scrape.
- **`scripts/bench-matrix.sh`** restarts the server per data point and records
  both client-observed and server-side latency.
- Sources formatted with the repo's own `.clang-format`.

### Fixed
- `CMakeLists.txt` compiled only `log.c`, `net.c` and `server.c`, so every file
  from day 3 onward was excluded from the build.
- `tests/CMakeLists.txt` registered 2 of the 11 test suites.
- `server.h` declared `server_run(int)` while `server.c` defined
  `server_run(int, volatile sig_atomic_t *)`.
- `net_make_reuseport_socket` had no prototype; neither did `conn_new` or
  `conn_free`.
- `spsc.h` used `alignas` without including `<stdalign.h>`.
- `test_net.c` used `errno` without including `<errno.h>`.
- `worker.c` referenced a `worker_metrics` type and a `w->m` field that did not
  exist anywhere.
- Removed `htn-days3-15.sh`, a 2,500-line scaffolding script, from the repo.

### Measured
- 200,000 req/s at 1200 concurrent connections, 0 errors; saturation near
  430K req/s
- Server-side p50 3.1 µs, p99 7.7 µs
- SPSC ring 130M ops/s, 7.6 ns/op
- Clean under AddressSanitizer, UBSan, ThreadSanitizer and Helgrind

## v1.0.0

First release. 15-day build:

- Days 1-2: toolchain, logging, blocking echo baseline
- Days 3-4: level- then edge-triggered epoll, non-blocking I/O
- Day 5: binary wire protocol + split-read-proof framer
- Day 6: zero-malloc connection pool (arena + free-list)
- Day 7: signalfd/eventfd/timerfd, race-free shutdown
- Days 8-9: SO_REUSEPORT share-nothing workers, CPU pinning, lock-free SPSC ring
- Day 10: per-worker HDR-histogram metrics
- Day 11: admin HTTP /metrics, /healthz, /ready (Prometheus format)
- Day 12: chaos client + ASan/UBSan/TSan hardening
- Day 13: benchmarking, perf flamegraph, tuning
- Day 14: Prometheus + Grafana + Docker Compose + soak test
- Day 15: docs, demo, v1.0.0 release
