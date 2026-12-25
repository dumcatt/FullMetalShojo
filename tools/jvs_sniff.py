#!/usr/bin/env python3
"""
jvs_sniff.py - PASSIVE two-adapter sniffer for the Type X Zero COM1 link
(PC <-> keychip/JVS board, with the card reader on the same bus).

Wiring (receive-only tap):
    adapter A  RX  <-- PC TX line   (PC -> board, "HOST")
    adapter B  RX  <-- PC RX line   (board -> PC, "DEV")
    both adapters GND <-- PC/board signal ground
    adapter TX pins: NOT connected. This script never writes to either port.

!! Level check before wiring !!
    The cabinet's COM1 is an RS-232 port (about +/-6..12 V). Use RS-232-level
    USB adapters (DB9 type, with a MAX232-style transceiver). A bare 3.3 V /
    5 V TTL adapter on RS-232 lines can be damaged and reads inverted data.
    If the line you tap is TTL instead, use TTL adapters. Measure if unsure.
    Always connect GND, or nothing decodes.

What it does:
    - reads both ports at once (one thread each), timestamps every chunk on
      one host clock, and saves:
        host.bin / dev.bin   raw bytes per direction
        chunks.jsonl         timestamped chunks + markers (for replay)
        decoded.txt          every decoded frame, full hex
        session.json         ports, baud, start time
    - decodes JVS frames live (SYNC 0xE0, MARK 0xD0 stuffing, checksum) and
      prints them in arrival order.

Keys while capturing (Windows console):
    m   insert a marker (e.g. press it right when you tap a card)
    b   cycle baud on both ports: 115200 -> 38400 -> 19200 -> 9600
    q   stop (Ctrl+C also works)

Usage:
    python jvs_sniff.py --list
    python jvs_sniff.py --host-port COM5 --dev-port COM6
    python jvs_sniff.py --host-port COM5 --dev-port COM6 --out D:\\caps\\boot1
    python jvs_sniff.py --host-port COM5 --dev-port COM6 --duration 180
    python jvs_sniff.py --replay captures\\20261221-120000\\chunks.jsonl
    python jvs_sniff.py --selftest

Tips:
    - Start the sniffer BEFORE powering the cabinet so the boot is captured
      from the first byte.
    - FTDI adapters: set Device Manager > Port Settings > Advanced >
      Latency Timer to 1 ms for tighter timestamps (default 16 ms).
    - Timestamps are when the PC received each chunk; the two adapters can
      differ by a millisecond or two. Request/reply order is still clear.
    - The live view prints each frame when its LAST byte arrives, stamped with
      the time its FIRST byte arrived, so lines can look slightly out of order.
      Run --replay on the saved chunks.jsonl for the strictly time-sorted view.
    - If you are not sure which adapter is on which line, just run it: the
      summary at the end says which port looks like requests and which looks
      like replies, so you can swap the arguments next time.

Scope: decode and diagnose only. It never transmits.
"""
from __future__ import annotations

import argparse
import json
import os
import queue
import random
import sys
import threading
import time
from datetime import datetime

SYNC = 0xE0
MARK = 0xD0
BAUDS = [115200, 38400, 19200, 9600]

# Hints only. A JVS request can pack several commands; only the first is named.
HOST_CMD = {
    0xFF: "bus reset (Taito keychip phase)",
    0xFE: "sense (Taito keychip phase)",
    0xF0: "RESET",
    0xF1: "SETADDR",
    0xF2: "COMM METHOD CHANGE",
    0x10: "READ ID",
    0x11: "CMD REV",
    0x12: "JV REV",
    0x13: "COMM VER",
    0x14: "FEATURES",
    0x80: "handshake 0x80",
    0x81: "handshake 0x81",
    0x85: "handshake 0x85",
    0x86: "handshake 0x86",
    0x26: "reader cmd 0x26",
    0x32: "reader cmd 0x32 (LED?)",
    0x61: "CARD POLL (AIC: FeliCa IDm)",
    0x66: "AIC CARD DATA",
    0x68: "reader cmd 0x68",
}
STATUS = {1: "OK", 2: "UNKNOWN CMD", 3: "CKSUM ERR/BUSY", 4: "OVERFLOW"}


class JvsStream:
    """Stateful JVS deframer; keeps partial frames across chunks."""

    def __init__(self):
        self.reset()
        self.cksum_fail = 0
        self.truncated = 0
        self.stray = 0

    def reset(self):
        self.collecting = False
        self.escaped = False
        self.dec = bytearray()
        self.wire = bytearray()
        self.t_start = None

    def feed(self, chunk: bytes, t_ns: int):
        out = []
        for b in chunk:
            if b == SYNC:
                if self.collecting and self.dec:
                    self.truncated += 1
                self.collecting = True
                self.escaped = False
                self.dec.clear()
                self.wire[:] = bytes([SYNC])
                self.t_start = t_ns
                continue
            if not self.collecting:
                if b != 0x00:          # 0x00 between frames = keepalive
                    self.stray += 1
                continue
            self.wire.append(b)
            if b == MARK:
                self.escaped = True
                continue
            v = (b + 1) & 0xFF if self.escaped else b
            self.escaped = False
            self.dec.append(v)
            if len(self.dec) < 2:
                continue
            need = 2 + self.dec[1]
            if len(self.dec) < need:
                continue
            ok = (sum(self.dec[:-1]) & 0xFF) == self.dec[-1]
            if not ok:
                self.cksum_fail += 1
            out.append((self.t_start, self.dec[0], bytes(self.dec[2:-1]),
                        bytes(self.wire), ok))
            self.reset()
        return out


def encode_frame(node: int, payload: bytes) -> bytes:
    """Same as gamecrypt.jvs.encode_jvs_frame (used by --selftest only)."""
    logical = bytes([node, len(payload) + 1]) + payload
    wire = bytearray([SYNC])
    for b in logical + bytes([sum(logical) & 0xFF]):
        if b in (SYNC, MARK):
            wire += bytes([MARK, (b - 1) & 0xFF])
        else:
            wire.append(b)
    return bytes(wire)


def describe(direction: str, payload: bytes) -> str:
    if not payload:
        return "(empty)"
    if direction == "HOST":
        c = payload[0]
        return f"cmd=0x{c:02x} {HOST_CMD.get(c, '')}".rstrip()
    s = payload[0]
    rep = f" rep=0x{payload[1]:02x}" if len(payload) > 1 else ""
    return f"status=0x{s:02x} {STATUS.get(s, '?')}{rep}"


class Stats:
    def __init__(self):
        self.frames = {"HOST": 0, "DEV": 0}
        self.status1 = {"HOST": 0, "DEV": 0}   # frames starting 0x01
        self.nodes = {"HOST": {}, "DEV": {}}

    def add(self, d, node, payload):
        self.frames[d] += 1
        if payload[:1] == b"\x01":
            self.status1[d] += 1
        self.nodes[d][node] = self.nodes[d].get(node, 0) + 1


def fmt_line(t_ms, d, node, payload, ok, cap=48):
    hx = payload.hex(" ")
    if cap and len(payload) > cap:
        hx = payload[:cap].hex(" ") + f" ... (+{len(payload) - cap})"
    flag = "" if ok else "  !! CKSUM FAIL"
    return (f"{t_ms:11.3f} ms  {d:<4} node=0x{node:02x} len={len(payload):3d}  "
            f"{describe(d, payload):<38} {hx}{flag}")


def summary(stats: Stats, streams, ports):
    print("\n==== summary ====")
    for d in ("HOST", "DEV"):
        s = streams[d]
        nodes = ", ".join(f"0x{n:02x}:{c}" for n, c in sorted(stats.nodes[d].items()))
        print(f"{d:<4} ({ports.get(d, '-')}): {stats.frames[d]} frames, "
              f"{s.cksum_fail} cksum fails, {s.truncated} truncated, "
              f"{s.stray} stray bytes; nodes {nodes or '-'}")
    # which port looks like replies? replies mostly start with status 0x01
    r = {d: (stats.status1[d] / stats.frames[d]) if stats.frames[d] else 0.0
         for d in ("HOST", "DEV")}
    if stats.frames["HOST"] >= 5 and stats.frames["DEV"] >= 5:
        if r["HOST"] > 0.6 and r["DEV"] < 0.3:
            print("HINT: the HOST port looks like REPLIES and DEV like requests "
                  "-> swap --host-port and --dev-port next time.")
        elif r["DEV"] > 0.6:
            print("HINT: port roles look right (DEV carries status-0x01 replies).")
    for d in ("HOST", "DEV"):
        if stats.frames[d] == 0 and streams[d].stray > 50:
            print(f"HINT: {d} saw bytes but no valid frames -> wrong baud, "
                  f"inverted/TTL levels, or no GND.")


# ---------------------------------------------------------------- capture
def capture(a):
    import serial  # pyserial

    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    out = a.out or os.path.join(os.getcwd(), "captures", stamp)
    os.makedirs(out, exist_ok=True)
    ports = {"HOST": a.host_port, "DEV": a.dev_port}
    sers = {}
    for d, p in ports.items():
        if not p:
            continue
        sers[d] = serial.Serial(port=p, baudrate=a.baud, bytesize=8,
                                parity="N", stopbits=1, timeout=0.01,
                                xonxoff=False, rtscts=False, dsrdtr=False)
    if not sers:
        sys.exit("give --host-port and/or --dev-port")

    raw = {d: open(os.path.join(out, f"{d.lower()}.bin"), "wb") for d in sers}
    jl = open(os.path.join(out, "chunks.jsonl"), "w", encoding="utf-8")
    dec = open(os.path.join(out, "decoded.txt"), "w", encoding="utf-8")
    t0 = time.perf_counter_ns()
    baud = a.baud
    with open(os.path.join(out, "session.json"), "w") as f:
        json.dump({"start": datetime.now().isoformat(timespec="seconds"),
                   "ports": ports, "baud": baud, "note": a.note or ""},
                  f, indent=2)

    q: "queue.Queue" = queue.Queue()
    stop = threading.Event()

    def reader(d):
        s = sers[d]
        while not stop.is_set():
            try:
                n = s.in_waiting
                data = s.read(n if n else 1)
            except Exception as e:  # unplugged, etc.
                q.put((time.perf_counter_ns(), d, None, f"{e}"))
                return
            if data:
                q.put((time.perf_counter_ns(), d, data, None))

    for d in sers:
        threading.Thread(target=reader, args=(d,), daemon=True).start()

    streams = {"HOST": JvsStream(), "DEV": JvsStream()}
    stats = Stats()
    marks = 0
    try:
        import msvcrt
    except ImportError:
        msvcrt = None

    print(f"capturing -> {out}")
    print(f"HOST={ports['HOST']}  DEV={ports['DEV']}  baud={baud}   "
          f"keys: m=marker  b=baud  q=quit")

    def log_marker(text):
        t = time.perf_counter_ns() - t0
        jl.write(json.dumps({"t_ns": t, "marker": text, "baud": baud}) + "\n")
        line = f"{t / 1e6:11.3f} ms  ---- {text} ----"
        print(line)
        dec.write(line + "\n")

    deadline = (time.monotonic() + a.duration) if a.duration else None
    try:
        while True:
            if deadline and time.monotonic() >= deadline:
                log_marker(f"--duration {a.duration}s reached")
                break
            if msvcrt and msvcrt.kbhit():
                k = msvcrt.getwch().lower()
                if k == "q":
                    break
                if k == "m":
                    marks += 1
                    log_marker(f"MARKER {marks}")
                if k == "b":
                    baud = BAUDS[(BAUDS.index(baud) + 1) % len(BAUDS)] \
                        if baud in BAUDS else BAUDS[0]
                    for s in sers.values():
                        s.baudrate = baud
                    for st in streams.values():
                        st.reset()
                    log_marker(f"BAUD -> {baud}")
            try:
                t, d, data, err = q.get(timeout=0.05)
            except queue.Empty:
                continue
            rel = t - t0
            if err:
                log_marker(f"{d} port error: {err}")
                continue
            raw[d].write(data)
            jl.write(json.dumps({"t_ns": rel, "dir": d, "hex": data.hex()}) + "\n")
            for (ts, node, payload, wire, ok) in streams[d].feed(data, rel):
                stats.add(d, node, payload)
                print(fmt_line(ts / 1e6, d, node, payload, ok))
                dec.write(fmt_line(ts / 1e6, d, node, payload, ok, cap=0) + "\n")
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        time.sleep(0.05)
        for s in sers.values():
            s.close()
        for f in list(raw.values()) + [jl, dec]:
            f.close()
        summary(stats, streams, ports)
        print(f"saved in {out}")


# ---------------------------------------------------------------- replay
def replay(path, cap=48):
    recs = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.strip():
                recs.append(json.loads(line))
    recs.sort(key=lambda r: r["t_ns"])          # stable: keeps file order on ties
    streams = {"HOST": JvsStream(), "DEV": JvsStream()}
    stats = Stats()
    events = []   # (t_ns, seq, line) - sorted by frame START time below
    seq = 0
    for r in recs:
        seq += 1
        if "marker" in r:
            events.append((r["t_ns"], seq,
                           f"{r['t_ns'] / 1e6:11.3f} ms  ---- {r['marker']} ----"))
            if r["marker"].startswith("BAUD"):
                for st in streams.values():
                    st.reset()
            continue
        d = r["dir"]
        for (ts, node, payload, wire, ok) in streams[d].feed(bytes.fromhex(r["hex"]), r["t_ns"]):
            stats.add(d, node, payload)
            events.append((ts, seq, fmt_line(ts / 1e6, d, node, payload, ok, cap)))
    for _, _, line in sorted(events, key=lambda e: (e[0], e[1])):
        print(line)
    ports = {}
    sj = os.path.join(os.path.dirname(os.path.abspath(path)), "session.json")
    if os.path.exists(sj):
        try:
            with open(sj) as f:
                ports = json.load(f).get("ports", {}) or {}
        except Exception:
            ports = {}
    summary(stats, streams, ports)


# ---------------------------------------------------------------- selftest
def selftest():
    rnd = random.Random(1)
    frames = [
        ("HOST", 0x00, bytes([0xFF])),                         # Taito bus reset
        ("HOST", 0x80, bytes([0xFE])),                         # Taito sense
        ("DEV", 0x00, bytes([0x01, 0x01]) + bytes(32)),        # reply w/ data
        ("HOST", 0xFF, bytes([0xF1, 0x01])),                   # setaddr
        ("DEV", 0x00, bytes([0x01, 0x01])),
        ("HOST", 0x01, bytes([0x10])),                         # read id
        ("DEV", 0x00, b"\x01\x01TAITO CORP.;RFID CTRL P.C.B.;Ver1.11\x00"),
        ("HOST", 0x01, bytes([0x61, 0xE0, 0xD0, 0xDF, 0xCF])),  # needs escaping
        ("DEV", 0x00, bytes([0x01, 0x01, 0xE0, 0xD0]) + bytes(range(8))),
    ]
    # 1) chunked decode per direction, with keepalive nulls and random splits
    wires = {"HOST": b"", "DEV": b""}
    for d, n, p in frames:
        wires[d] += b"\x00\x00" + encode_frame(n, p)
    for d in wires:
        st = JvsStream()
        got = []
        w = wires[d]
        i = 0
        while i < len(w):
            k = rnd.randint(1, 7)
            got += st.feed(w[i:i + k], i)
            i += k
        want = [(n, p) for dd, n, p in frames if dd == d]
        assert [(g[1], g[2]) for g in got] == want, (d, got, want)
        assert all(g[4] for g in got) and st.cksum_fail == 0, d
    # 2) checksum failure is detected
    bad = bytearray(encode_frame(0x01, b"\x61"))
    bad[-1] ^= 0x55
    st = JvsStream()
    g = st.feed(bytes(bad), 0)
    assert len(g) == 1 and not g[0][4] and st.cksum_fail == 1
    # 3) replay file round trip, interleaved by time
    import tempfile
    tmp = tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False,
                                      encoding="utf-8")
    t = 0
    for d, n, p in frames:
        w = encode_frame(n, p)
        half = len(w) // 2
        tmp.write(json.dumps({"t_ns": t, "dir": d, "hex": w[:half].hex()}) + "\n")
        tmp.write(json.dumps({"t_ns": t + 1000, "dir": d, "hex": w[half:].hex()}) + "\n")
        t += 2_000_000
    tmp.write(json.dumps({"t_ns": t, "marker": "MARKER 1", "baud": 115200}) + "\n")
    tmp.close()
    print("---- replay of synthetic session ----")
    replay(tmp.name)
    os.unlink(tmp.name)
    print("\nSELFTEST OK")


def main():
    ap = argparse.ArgumentParser(description="passive two-adapter JVS sniffer")
    ap.add_argument("--host-port", help="adapter whose RX is on the PC TX line")
    ap.add_argument("--dev-port", help="adapter whose RX is on the PC RX line")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--out", help="output folder (default ./captures/<time>)")
    ap.add_argument("--note", help="free text saved in session.json")
    ap.add_argument("--duration", type=float,
                    help="stop automatically after this many seconds")
    ap.add_argument("--list", action="store_true", help="list serial ports")
    ap.add_argument("--replay", help="decode a saved chunks.jsonl")
    ap.add_argument("--full", action="store_true", help="replay: no hex truncation")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.list:
        import serial.tools.list_ports as lp
        for p in lp.comports():
            print(f"{p.device:<8} {p.description}  [{p.hwid}]")
        return
    if a.selftest:
        return selftest()
    if a.replay:
        return replay(a.replay, cap=0 if a.full else 48)
    capture(a)


if __name__ == "__main__":
    main()
