# Architecture

The whole design follows from one decision: **share nothing between workers**.
Every other choice here is either a consequence of that or a check that it
actually holds.

## Process shape

```mermaid
flowchart TB
    subgraph kernel["Kernel"]
        LB["SO_REUSEPORT hash<br/>4-tuple to listener"]
    end

    C["clients :9100"] --> LB

    LB --> W0
    LB --> W1
    LB --> WN

    subgraph workers["Worker threads - one per core, nothing shared"]
        W0["worker 0<br/>epoll set - conn pool - histogram"]
        W1["worker 1<br/>epoll set - conn pool - histogram"]
        WN["worker N<br/>epoll set - conn pool - histogram"]
    end

    W0 -.->|"SPSC ring"| LOG["log drain thread"]
    W1 -.->|"SPSC ring"| LOG
    WN -.->|"SPSC ring"| LOG

    W0 -.->|"relaxed atomic read"| ADM
    W1 -.->|"relaxed atomic read"| ADM
    WN -.->|"relaxed atomic read"| ADM

    ADM["admin thread :9101<br/>/metrics /healthz /ready"]
    ADM --> P["Prometheus"] --> G["Grafana"]

    MAIN["main thread<br/>signalfd, parked"] -.->|"eventfd on SIGINT"| workers
```

Solid arrows are the data path. Dotted arrows are everything that is *not*
on the data path, which is the point: no worker ever waits on another worker,
on the logger, or on a scrape.

## Why SO_REUSEPORT instead of one accept loop

The obvious design is one thread accepting and handing connections to a pool.
That hand-off is a queue, the queue needs a lock, and the lock is contended by
every accept. It also creates the thundering-herd problem when several threads
wait on one listening socket.

With `SO_REUSEPORT`, each worker opens its own listening socket on the same
port and the kernel hashes the connection's 4-tuple to exactly one of them.
There is no shared accept queue, no lock, and no hand-off: a connection is
born on the worker that will own it for life.

The cost is that balancing is by hash, not by load. A worker unlucky enough to
receive several long-lived heavy connections cannot shed them. For a workload
of many short, similar requests that trade is clearly worth it.

## Why edge-triggered, and why `EPOLLONESHOT`

Level-triggered epoll re-reports a readable fd on every wait until it is
drained. That is forgiving and it is what `src/server.c` (the single-threaded
reference loop) uses.

The workers use edge-triggered plus `EPOLLONESHOT`, which is stricter on both
counts:

- **Edge-triggered** reports a transition, so the handler *must* read until
  `EAGAIN`. Stop early and the remaining bytes are stranded until the peer
  sends more — a hang, not an error.
- **`EPOLLONESHOT`** disarms the fd once it fires. It cannot be reported again
  until the owning worker re-arms it, which is what makes single ownership a
  guarantee rather than a convention. Every path out of the handler must
  either re-arm or close; there is no third option.

The listening socket stays level-triggered on purpose. A connection arriving
while the worker is mid-drain re-notifies instead of being silently stranded,
and one extra accept wakeup is cheap.

## Connection pool: no malloc in steady state

`conn_pool_t` is one `calloc` of `capacity × sizeof(conn_t)` at startup, with
the free list threaded through a `next` pointer that lives *inside* `conn_t`
— no side table, no allocation to track an allocation.

- acquire = pop the head, zero the slot, `O(1)`
- release = push onto the head, `O(1)`

Zeroing on acquire rather than release is what makes reuse safe: no stale rx
bytes, no stale framer state, and the cost lands on the accept path instead of
the close path.

Exhaustion returns `NULL` and the server closes the incoming connection
immediately. Shedding load at the door is honest; queueing it is how a server
turns a spike into an outage.

## Metrics without a lock

The admin thread has to read counters the workers are actively writing. The
usual answers are a mutex (contention on the hot path) or a seqlock (retry
loops). Neither is necessary here, because each histogram and each counter has
**exactly one writer**.

With a single writer, a relaxed load followed by a relaxed store *is* a correct
increment — no `lock xadd`, no cache-line ping-pong. Using `_Atomic` with
`memory_order_relaxed` rather than a plain `uint64_t` costs nothing on x86 and
buys two things: it is well-defined under the C11 memory model, and
ThreadSanitizer stops reporting it as a race, so the remaining reports are all
real.

Readers get a slightly stale snapshot. For a metrics endpoint that is exactly
the right trade.

## The SPSC ring, and what it is actually for

A worker must never call `write(2)` or take a stdio lock on the hot path: one
blocking log line stalls every connection that worker owns.

So each worker formats into a preallocated slot in its own ring and pushes a
pointer. A single drain thread does the I/O. The ring is:

- **wait-free on both sides** — no CAS, no retry loop
- **one acquire/release pair per side** — the producer's release store to
  `head` publishes the slot write; the consumer's release store to `tail`
  publishes that the slot is free
- **cache-line separated** — `head` and `tail` are `alignas(64)` so the
  producer's store never invalidates the line the consumer is reading

The consumer is deliberately two-phase (`peek` then `commit`) rather than a
single `pop`. A plain pop advances `tail` before the consumer has read the
record it points at, which would let the producer overwrite a record mid-read.
`peek`/`commit` holds the slot until the read is done.

When the ring is full the producer **drops the record and counts it**
(`htn_log_records_dropped_total`). Losing a log line is strictly better than
adding latency to request handling, and the counter means the loss is visible
rather than silent.

Measured standalone: **~130M ops/sec, 7.6 ns/op** (`bench/bench_spsc`).

## Shutdown

`SIGINT`/`SIGTERM` are blocked in the main thread before any worker is spawned,
so the mask is inherited and signals arrive *only* on a `signalfd`. No worker is
ever interrupted mid-syscall, and there is no async-signal-safety problem
because no signal handler runs at all.

The main thread parks on `epoll_wait` with an infinite timeout — zero CPU while
the server runs. On a signal it:

1. flips `/ready` to 503, so a load balancer stops routing before anything is
   torn down
2. posts each worker's `eventfd`, which is what breaks their `epoll_wait(-1)`
3. joins every worker, then stops the admin thread
4. drains the log rings so shutdown messages are not lost

## Latency: two numbers, deliberately

`/metrics` reports **server-side handling latency** — event dequeue to response
queued. `bench/htn_load` reports **client-observed end-to-end latency** with
coordinated-omission correction.

They differ by orders of magnitude (µs versus ms) and both are true. The gap is
queueing delay, scheduler latency and network stack time. Reporting only the
first would flatter the server; reporting only the second would hide where the
time actually goes. See [bench/README.md](../bench/README.md).

## Source map

| Path              | Responsibility                                        |
|-------------------|-------------------------------------------------------|
| `src/main.c`      | CLI, lifecycle, signalfd, ordered shutdown             |
| `src/worker.c`    | per-core epoll loop, accept, data path, metrics        |
| `src/pool.c`      | arena + intrusive free-list connection pool            |
| `src/framer.c`    | split-read-proof frame assembly                        |
| `src/proto.c`     | header encode/decode, big-endian on the wire           |
| `src/spsc.c`      | lock-free ring (header carries the hot inline path)    |
| `src/logring.c`   | async per-worker logging over the ring                 |
| `src/hdr.c`       | fixed-bucket HDR histogram, relaxed atomics            |
| `src/admin.c`     | HTTP admin surface, Prometheus exposition              |
| `src/events.c`    | signalfd / eventfd / timerfd helpers                   |
| `src/server.c`    | single-threaded reference loop (day 3/4, kept for tests)|
| `src/net.c`       | socket setup, `SO_REUSEPORT`, `TCP_NODELAY`            |
