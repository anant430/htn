# HTN wire protocol v1

A deliberately small binary protocol. It exists to make the framing problem
real, using a length-prefixed frame that TCP is free to split anywhere, without
dragging in the parsing surface of HTTP.

## Frame layout

Every frame is an 8-byte header followed by exactly `payload_len` bytes.

```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|            magic              |    version    |     type      |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                         payload_len                           |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               |
:                     payload (payload_len bytes)               :
|                                                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

| Field         | Size | Value                                        |
|---------------|------|----------------------------------------------|
| `magic`       | 2    | `0x4854` (`'H'`, `'T'`)                      |
| `version`     | 1    | `1`                                          |
| `type`        | 1    | see table below                              |
| `payload_len` | 4    | `0 .. 8192`                                  |

All multi-byte integers are **big-endian**. Not because the wire cares, but
because a hex dump then reads left to right in the order the fields are
written, and every host agrees regardless of its own byte order.

## Frame types

| Type    | Value | Direction       | Payload   | Meaning                              |
|---------|-------|-----------------|-----------|--------------------------------------|
| `PING`  | 1     | client → server | empty     | liveness probe                       |
| `PONG`  | 2     | server → client | empty     | reply to `PING`                      |
| `ECHO`  | 3     | both            | 0-8192 B  | server returns the payload unchanged |
| `ERROR` | 255   | server → client | empty     | protocol violation; close follows    |

## Validation

A header is rejected, meaning `ERROR` is sent and the connection is closed, when:

- `magic != 0x4854`
- `version != 1`
- `payload_len > 8192`
- `type` is not a type the server accepts (`PING` or `ECHO`)

The payload cap is the reason the server can promise a bounded response: the
transmit buffer is sized so one maximum frame always fits, which removes the
partial-response state machine entirely.

## Framing rules

TCP is a byte stream. It offers no guarantee that one `write()` becomes one
`read()`, and a correct reader must survive every split:

- a header arriving one byte at a time across eight wakeups
- a header and payload split at any offset
- several complete frames delivered in a single read
- a complete frame followed by the first two bytes of the next one

The framer (`src/framer.c`) is a two-state machine (`NEED_HEADER`,
`NEED_PAYLOAD`) that accumulates into per-connection storage and returns
`FRAME_READY` only when a whole frame is present. It is driven by
`tests/test_framer.c` at every split boundary, and end-to-end over real
sockets by `tests/test_server.c` (`/split_reads`, `/pipelined`).

## Pipelining

Clients may send frames back to back without waiting. The server drains
everything buffered from one wakeup and answers in order. Responses appear in
request order on the same connection.

## Example exchange

Client sends `PING`:

```
48 54 01 01 00 00 00 00
```

Server replies `PONG`:

```
48 54 01 02 00 00 00 00
```

Client sends `ECHO` with `"hi"`:

```
48 54 01 03 00 00 00 02 68 69
```

Server replies with the same frame back:

```
48 54 01 03 00 00 00 02 68 69
```

## Reference client

`scripts/htn-client.py` speaks the protocol in ~50 lines of Python and is the
quickest way to poke a running server by hand. `scripts/chaos.py` speaks it
badly on purpose: truncated headers, absurd lengths, random bytes, RST
mid-frame. That is the more useful of the two.
