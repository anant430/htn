#!/usr/bin/env python3
"""Minimal HTN protocol client - the quickest way to poke a running server.

usage:
  htn-client.py ping                    send PING, expect PONG
  htn-client.py echo "some text"        send ECHO, expect it back
  htn-client.py split "some text"       send an ECHO one byte at a time
  htn-client.py pipeline                three frames in one write
  htn-client.py all                     run every check (default)

  --host H  --port P                    default 127.0.0.1:9100
"""
import argparse
import socket
import struct
import sys
import time

MAGIC, VER = 0x4854, 1
PING, PONG, ECHO, ERROR = 1, 2, 3, 255
NAMES = {PING: "PING", PONG: "PONG", ECHO: "ECHO", ERROR: "ERROR"}


def frame(t, payload=b""):
    return struct.pack(">HBBI", MAGIC, VER, t, len(payload)) + payload


def read_frame(s):
    hdr = b""
    while len(hdr) < 8:
        b = s.recv(8 - len(hdr))
        if not b:
            raise EOFError("server closed while reading header")
        hdr += b
    magic, ver, t, plen = struct.unpack(">HBBI", hdr)
    if magic != MAGIC or ver != VER:
        raise ValueError(f"bad header: magic={magic:#06x} ver={ver}")
    pay = b""
    while len(pay) < plen:
        b = s.recv(plen - len(pay))
        if not b:
            raise EOFError("server closed while reading payload")
        pay += b
    return t, pay


def connect(host, port):
    s = socket.create_connection((host, port), timeout=5)
    s.settimeout(5)
    return s


def do_ping(host, port):
    with connect(host, port) as s:
        s.sendall(frame(PING))
        t, _ = read_frame(s)
        assert t == PONG, f"expected PONG, got {NAMES.get(t, t)}"
        print("PING -> PONG ok")


def do_echo(host, port, msg):
    payload = msg.encode()
    with connect(host, port) as s:
        s.sendall(frame(ECHO, payload))
        t, pay = read_frame(s)
        assert t == ECHO and pay == payload, f"echo mismatch: {NAMES.get(t, t)} {pay!r}"
        print(f"ECHO -> {pay.decode()!r} ok")


def do_split(host, port, msg):
    """One byte per write. Exposes 'read once and stop' bugs in an
    edge-triggered handler, and any framer that assumes whole frames."""
    payload = msg.encode()
    with connect(host, port) as s:
        for byte in frame(ECHO, payload):
            s.sendall(bytes([byte]))
            time.sleep(0.01)
        t, pay = read_frame(s)
        assert t == ECHO and pay == payload, "split-read framing failed"
        print(f"split-read ECHO ({len(payload) + 8} writes) ok")


def do_pipeline(host, port):
    """Three frames in a single write: the server must answer all of them,
    in order, from one wakeup."""
    with connect(host, port) as s:
        s.sendall(frame(ECHO, b"one") + frame(PING) + frame(ECHO, b"three"))
        got = [read_frame(s) for _ in range(3)]
        assert got[0] == (ECHO, b"one"), got[0]
        assert got[1][0] == PONG, got[1]
        assert got[2] == (ECHO, b"three"), got[2]
        print("pipelined ECHO/PING/ECHO ok")


def main():
    ap = argparse.ArgumentParser(description="HTN protocol client")
    ap.add_argument("command", nargs="?", default="all",
                    choices=["ping", "echo", "split", "pipeline", "all"])
    ap.add_argument("message", nargs="?", default="hello htn protocol")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=9100)
    a = ap.parse_args()

    try:
        if a.command in ("ping", "all"):
            do_ping(a.host, a.port)
        if a.command in ("echo", "all"):
            do_echo(a.host, a.port, a.message)
        if a.command in ("split", "all"):
            do_split(a.host, a.port, "dribble")
        if a.command in ("pipeline", "all"):
            do_pipeline(a.host, a.port)
    except (AssertionError, EOFError, ValueError, OSError) as e:
        print(f"FAIL: {e}", file=sys.stderr)
        return 1

    if a.command == "all":
        print("ALL OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
