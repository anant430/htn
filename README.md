<div align="center">

# ⚡ HTN: High-Throughput Network Server

**A multithreaded, share-nothing epoll TCP server in C11. One worker per core, zero locks on the hot path, zero malloc in steady state.**

[![CI](https://github.com/kksahu444/htn/actions/workflows/ci.yml/badge.svg)](https://github.com/kksahu444/htn/actions/workflows/ci.yml)
[![C11](https://img.shields.io/badge/C-11-00599C?logo=c&logoColor=white)](CMakeLists.txt)
[![Linux](https://img.shields.io/badge/Linux-epoll-FCC624?logo=linux&logoColor=black)](docs/architecture.md)
[![CMake](https://img.shields.io/badge/CMake-3.20+-064F8C?logo=cmake&logoColor=white)](CMakeLists.txt)
[![Prometheus](https://img.shields.io/badge/Prometheus-metrics-E6522C?logo=prometheus&logoColor=white)](#observability)
[![Grafana](https://img.shields.io/badge/Grafana-dashboard-F46800?logo=grafana&logoColor=white)](deploy/grafana/dashboards/htn.json)
[![Docker](https://img.shields.io/badge/Docker-compose-2496ED?logo=docker&logoColor=white)](docker-compose.yml)
[![License](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

**Share-nothing workers · Lock-free SPSC ring · Zero-malloc pool · HDR histograms · Prometheus + Grafana**

[Quickstart](#quickstart) • [Benchmarks](#benchmarks) • [Architecture](docs/architecture.md) • [Protocol](docs/protocol.md) • [Design decisions](#design-decisions) • [Verification](#verification) • [Limitations](#limitations)

![Throughput](https://img.shields.io/badge/throughput-200K_req%2Fs-blue?style=flat-square)
![Latency](https://img.shields.io/badge/server_p99-7.7μs-blueviolet?style=flat-square)
![SPSC](https://img.shields.io/badge/SPSC_ring-130M_ops%2Fs-orange?style=flat-square)
![Tests](https://img.shields.io/badge/tests-41_across_11_suites-success?style=flat-square)
![Sanitizers](https://img.shields.io/badge/ASan_UBSan_TSan_Helgrind-clean-success?style=flat-square)

</div>

---

Most "fast server" projects are a single `epoll_wait` loop with a thread pool bolted on,
benchmarked by a closed-loop client that hides its own tail latency. This one is built the
other way round: every design choice is one a production server actually has to make, and
every number on this page comes from a run you can reproduce with one command
(`scripts/bench-matrix.sh`).

**200,000 requests/second across 1200 concurrent connections, zero errors, 7.7 µs server-side
p99**, measured on a 12-core laptop with the load generator sharing the same CPU.

---

## Highlights

| | |
|---|---|
| 🧵 **Share-nothing workers** | `SO_REUSEPORT` gives every worker its own listening socket. No shared accept queue, no lock, no hand-off. A connection is born on the worker that owns it for life. |
| 🚫 **Zero malloc in steady state** | One arena at startup, free list threaded through the connection struct itself. `O(1)` acquire and release, no allocator lock, no fragmentation. |
| 🔓 **Lock-free everywhere it counts** | Wait-free SPSC ring for async logging (**130M ops/s, 7.6 ns/op**), relaxed-atomic metrics with a single writer per counter. No mutex on any hot path. |
| 📐 **Split-read-proof framing** | A two-state framer that survives a header arriving one byte at a time, several frames in one read, and every boundary in between. |
| 📊 **Real observability** | HDR histograms merged lock-free into a Prometheus endpoint, Grafana dashboard, and seven alert rules with thresholds set from measured behaviour. |
| ✅ **Verified, not asserted** | 41 tests over 11 suites, including end-to-end tests through real sockets, clean under ASan, UBSan, ThreadSanitizer *and* Helgrind, on gcc and clang, every push. |

---

## Architecture

```mermaid
flowchart TB
    C["clients :9100"] --> LB["kernel SO_REUSEPORT hash"]

    LB --> W0["worker 0<br/>epoll · pool · histogram"]
    LB --> W1["worker 1<br/>epoll · pool · histogram"]
    LB --> WN["worker N<br/>epoll · pool · histogram"]

    W0 -.->|SPSC ring| LOG["log drain thread"]
    W1 -.->|SPSC ring| LOG
    WN -.->|SPSC ring| LOG

    W0 -.->|relaxed atomic| ADM["admin :9101<br/>/metrics /healthz /ready"]
    W1 -.-> ADM
    WN -.-> ADM

    ADM --> P["Prometheus"] --> G["Grafana"]

    MAIN["main thread<br/>signalfd, parked"] -.->|eventfd| W0
```

Solid arrows are the data path. Dotted arrows are everything that is *not*. No worker ever
waits on another worker, on the logger, or on a metrics scrape.

Full walkthrough of the reasoning: **[docs/architecture.md](docs/architecture.md)**.

---

## Quickstart

```bash
git clone https://github.com/kksahu444/htn && cd htn

./scripts/build.sh Release
./build-release/htn 4                    # 4 workers · data :9100 · admin :9101

curl -s localhost:9101/healthz           # ok
curl -s localhost:9101/metrics | head    # Prometheus exposition
```

Talk to it:

```bash
python3 scripts/htn-client.py ping
python3 scripts/htn-client.py echo "hello"
```

### Full observability stack

```bash
docker compose up -d --build
# Grafana  http://localhost:3000   (dashboard: "HTN Server", anonymous auth on)
# Prometheus http://localhost:9090
```

### Options

```
htn [workers] [--port N] [--admin-port N] [--pool N] [--no-pin] [--version]
```

| Flag | Default | Notes |
|---|---|---|
| `workers` | online CPUs | one epoll loop + pool + histogram each |
| `--port` | `9100` | binary protocol |
| `--admin-port` | `9101` | `/metrics`, `/healthz`, `/ready` |
| `--pool` | `1024` | connections per worker; exhaustion sheds, never queues |
| `--no-pin` | off | skip CPU pinning (containers with restricted affinity) |

---

## Benchmarks

Measured on a 12th Gen Intel Core i5-1235U (12 cores), gcc 13.3 `-O3 -march=native`.
The load generator shares the CPU with the server, so client-side tails are **pessimistic**.

| Connections | Target | Achieved | Client p50 | Client p99 | Server p50 | Server p99 |
|---|---|---|---|---|---|---|
| 200  | 25,000  | 25,000  | 0.053 ms | 1.31 ms | 2.8 µs | 7.2 µs |
| 600  | 100,000 | 99,997  | 0.055 ms | 5.51 ms | 2.9 µs | 7.4 µs |
| 1200 | 100,000 | 99,995  | 0.055 ms | 5.77 ms | 3.1 µs | 7.4 µs |
| **1200** | **200,000** | **199,993** | **0.262 ms** | **8.39 ms** | **3.1 µs** | **7.7 µs** |

Every target up to 200K was met to within 0.01%, with zero protocol or I/O errors across
1.6M requests per run. Throughput plateaus near **430K req/s**, where latency goes vertical:
the signature of a saturated queue.

Worker scaling at 300K req/s, 1200 connections:

| Workers | Achieved | p99 |
|---|---|---|
| 4 | 262,859 | 2,819 ms |
| 8 | 299,128 | 503 ms |
| 12 | 299,945 | **36 ms** |

**Two latency numbers, deliberately.** Server-side measures event dequeue → response queued;
client-side measures intended send time → reply received, which includes queueing, scheduler
delay and the kernel network stack. They differ by ~1000×. Each measures a different thing, so both are reported.

The load generator is **open-loop with coordinated-omission correction**. Latency is measured
from when a request was *due*, not when it went out. A closed-loop client slows down exactly
when the server does, so the queue never builds and the tail never appears; reported p99s from
such clients can be off by orders of magnitude. Same correction [wrk2](https://github.com/giltene/wrk2)
applies, for the same reason.

Reproduce everything: **[bench/README.md](bench/README.md)**

```bash
./scripts/bench-matrix.sh          # full matrix -> bench/results.csv
./build-release/bench_spsc         # SPSC microbenchmark
./scripts/soak.sh 4                # 4-hour soak -> bench/soak.csv
```

---

## Design decisions

The interesting part of this project is the trade-offs, not the syscalls.

<table>
<tr><th width="26%">Decision</th><th>Reasoning</th></tr>

<tr><td><b><code>SO_REUSEPORT</code> over a shared accept loop</b></td>
<td>One accepting thread handing connections to a pool means a queue, and a queue means a lock contended by every accept. With <code>SO_REUSEPORT</code> the kernel hashes each connection's 4-tuple to exactly one listener: no shared queue, no lock, no hand-off. <b>Cost:</b> balancing is by hash, not by load; a worker that draws several heavy long-lived connections cannot shed them.</td></tr>

<tr><td><b>Edge-triggered + <code>EPOLLONESHOT</code></b></td>
<td><code>EPOLLONESHOT</code> disarms an fd once it fires, so it cannot be reported again until the owning worker re-arms it. That is what turns single ownership from a convention into a guarantee. <b>Cost:</b> every path out of the handler must re-arm or close; there is no third option. The listening socket stays level-triggered so a connection arriving mid-drain re-notifies instead of being stranded.</td></tr>

<tr><td><b>Arena + intrusive free list</b></td>
<td>The free-list pointer lives inside <code>conn_t</code>, so tracking a free slot costs nothing extra. Slots are zeroed on <i>acquire</i>, not release, so there are no stale rx bytes, no stale framer state, and the cost lands on the accept path rather than the close path.</td></tr>

<tr><td><b>Shed on pool exhaustion</b></td>
<td>Exhaustion returns <code>NULL</code> and the connection is closed immediately. Queueing an overload is how a server turns a traffic spike into an outage; refusing at the door keeps the requests it does serve fast.</td></tr>

<tr><td><b>Relaxed atomics, no lock, for metrics</b></td>
<td>Each histogram and counter has exactly one writer, so a relaxed load followed by a relaxed store <i>is</i> a correct increment, with no <code>lock xadd</code>, no cache-line ping-pong. Using <code>_Atomic</code> instead of plain <code>uint64_t</code> costs nothing on x86 and buys two things: it is well-defined under the C11 memory model, and TSan stops reporting it, so every remaining report is real. <b>Cost:</b> readers see a slightly stale snapshot, which is what a metrics endpoint wants.</td></tr>

<tr><td><b>SPSC ring for logging, not for work</b></td>
<td>A worker must never call <code>write(2)</code> or take a stdio lock on the hot path: one blocking log line stalls every connection that worker owns. So each worker formats into its own preallocated slot and a single drain thread does the I/O. The consumer is two-phase (<code>peek</code>/<code>commit</code>) rather than a single <code>pop</code>, because a plain pop would advance <code>tail</code> before reading the record, letting the producer overwrite it mid-read.</td></tr>

<tr><td><b>Drop log records under pressure</b></td>
<td>A full ring drops and <i>counts</i> (<code>htn_log_records_dropped_total</code>). Losing a log line is strictly better than adding latency to request handling, and and the counter makes the loss visible rather than silent.</td></tr>

<tr><td><b><code>signalfd</code> instead of a signal handler</b></td>
<td>Signals are blocked in the main thread before any worker spawns, so the mask is inherited and delivery happens only on an fd. No worker is interrupted mid-syscall, and there is no async-signal-safety problem because no handler ever runs.</td></tr>

<tr><td><b>Fixed-bucket HDR histogram</b></td>
<td>Constant <i>relative</i> precision (~6%) across ten orders of magnitude at fixed memory. p99.9 of a microsecond distribution and p50 of a second-scale one both resolve without unbounded storage. <b>Cost:</b> values are bucket lower bounds, so percentiles carry that ~6% error, stated rather than hidden.</td></tr>

<tr><td><b>Both TSan <i>and</i> Helgrind in CI</b></td>
<td>They disagree by design. TSan instruments at compile time and reasons about the C11 memory model, so it understands relaxed atomics. Helgrind works on the binary and models pthreads, so it catches lock-order inversion and API misuse that TSan cannot, but flags the lock-free ring as a race. Those specific paths are suppressed (<a href="deploy/helgrind.supp">deploy/helgrind.supp</a>) so the rest of its output stays meaningful.</td></tr>
</table>

---

## Protocol

8-byte big-endian header, then `payload_len` opaque bytes.

```
+--------+------+------+----------------+
| magic  | ver  | type |  payload_len   |     magic = 0x4854 ('H','T')
|  2 B   | 1 B  | 1 B  |      4 B       |     max payload = 8 KiB
+--------+------+------+----------------+
```

| Type | Value | Payload | Meaning |
|---|---|---|---|
| `PING` | 1 | none | liveness probe |
| `PONG` | 2 | none | reply to `PING` |
| `ECHO` | 3 | 0-8192 B | payload returned unchanged |
| `ERROR` | 255 | none | protocol violation; close follows |

Big-endian so a hex dump reads left to right in field order, and every host agrees regardless
of its own byte order. Clients may pipeline freely; responses come back in request order.

Full specification: **[docs/protocol.md](docs/protocol.md)**

---

## Observability

`GET :9101/metrics` returns the Prometheus text exposition:

| Metric | Type | |
|---|---|---|
| `htn_requests_total` | counter | frames answered |
| `htn_bytes_in_total` / `_out_total` | counter | bytes moved |
| `htn_connections_accepted_total` / `_closed_total` | counter | a persistent gap means a leaked slot |
| `htn_connections_active` | gauge | live slots across all pools |
| `htn_errors_total` | counter | protocol violations + I/O failures |
| `htn_log_records_dropped_total` | counter | async log ring back-pressure |
| `htn_request_latency_seconds{quantile}` | summary | p50 / p90 / p99 / p99.9, merged from every worker |
| `htn_uptime_seconds`, `htn_workers`, `htn_build_info` | gauge | build and lifecycle metadata |

`GET :9101/healthz` is liveness. `GET :9101/ready` is readiness, which flips to `200` only after
every worker is running and back to `503` at the first sign of shutdown, so a load balancer
drains before anything is torn down.

Seven alert rules ship in [`deploy/prometheus/rules.yml`](deploy/prometheus/rules.yml), with
thresholds set from measured behaviour rather than round numbers, including a connection-leak
rule that fires on the *derivative* of active connections, not a fixed ceiling.

---

## Verification

```bash
./scripts/test.sh Debug      # 41 tests, 11 suites
./scripts/test.sh Asan       # + AddressSanitizer + UBSan
./scripts/tsan.sh            # + ThreadSanitizer
./scripts/helgrind.sh        # + Helgrind
python3 scripts/chaos.py     # adversarial client
```

| Suite | Covers |
|---|---|
| `test_server` | **end-to-end through real sockets**: ping/pong, echo, one-byte-at-a-time splits, pipelining, bad magic, unknown type, 64 concurrent clients across 4 workers, abrupt RST, all asserting no pool slot leaks |
| `test_framer` | split-read torture at every boundary |
| `test_proto` | header pinned against a literal wire image, not against itself |
| `test_spsc` | FIFO order under 2M concurrent items |
| `test_logring` | drop accounting: written + dropped == produced, under concurrency |
| `test_pool` | acquire/release/exhaustion, slot cleanliness on reuse |
| `test_admin` | exposition format + live HTTP surface |
| `test_hdr`, `test_net`, `test_conn`, `test_events` | unit-level |

`scripts/chaos.py` attacks the running server on purpose: byte-dribbled frames, half-close,
`SO_LINGER` RST mid-frame, a header claiming a 10 MB payload, random bytes, 200 stalled
slowloris connections, a 500-connection flood. The server survives all of it.

Every push runs **gcc × clang × (Debug, Asan)**, TSan, Helgrind, a release smoke test that
drives real traffic and asserts the metrics agree, a Docker image build with a health check,
and a `clang-format` check.

---

## Layout

```
src/            worker.c (epoll loop, data path) · pool.c · framer.c · spsc.c
                logring.c · hdr.c · admin.c · proto.c · net.c · events.c
include/htn/    public headers; spsc.h carries the hot inline path
tests/          11 munit suites, including end-to-end test_server.c
bench/          htn_load.c (open-loop, CO-corrected) · bench_spsc.c · results.csv
scripts/        build · test · tsan · helgrind · wrk2 · bench-matrix · soak
                flamegraph · chaos · htn-client
deploy/         prometheus rules · grafana dashboard · helgrind suppressions
docs/           architecture.md · protocol.md
```

---

## Limitations

Stated plainly, because a project that claims none is not being measured hard enough.

- **Linux only.** `epoll`, `eventfd`, `signalfd`, `timerfd` and `SO_REUSEPORT` are all
  Linux-specific. CMake fails fast on other platforms rather than half-working.
- **IPv4 only.** No `AF_INET6` listener yet.
- **No TLS.** Terminate upstream.
- **`SO_REUSEPORT` balances by hash, not by load.** A worker that draws several heavy
  long-lived connections cannot shed them to an idle peer.
- **Benchmarks are single-host.** The load generator shares the CPU with the server, so
  client-side tails are pessimistic and the ~430K req/s ceiling is partly the client's.
- **Numbers are from one machine.** A 12-core i5-1235U laptop under WSL2. Reproduce on your
  own hardware before trusting them. That is what `scripts/bench-matrix.sh` is for.
- **Percentiles carry ~6% error** by construction of the fixed-bucket histogram.
- **The echo/ping workload is deliberately trivial**, which isolates server overhead from
  application work. A real handler would shift the picture.

---

<div align="center">

**[Architecture](docs/architecture.md)** · **[Protocol](docs/protocol.md)** · **[Benchmarks](bench/README.md)** · **[Changelog](CHANGELOG.md)**

MIT licensed. Built from scratch in C11.

</div>
