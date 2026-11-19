#!/usr/bin/env python3
"""UDP peer for RtwBench (tools/RtwBench.c), the Amiga-side throughput harness.

    python3 tools/bench_server.py            # listen on 0.0.0.0:5201
    python3 tools/bench_server.py --selftest # protocol check on the loopback

Datagram header (big endian): "RTWB", cmd, 3 x 0, seq(4), aux(4), payload.
  D data     E end     R result(pkts, bytes, usec, maxseq)
  W download request: aux = datagram size, +16 rate kbit/s, +20 seconds
  P ping     Q pong
Open UDP port 5201 in the PC's firewall; the PC must be in the Amiga's WiFi
subnet (and the AP must not isolate clients).
"""
import argparse
import socket
import struct
import threading
import time

MAGIC = b"RTWB"
HDR = 16


def pack(cmd: bytes, seq: int, aux: int, extra: bytes = b"", size: int = HDR) -> bytes:
    d = MAGIC + cmd + b"\0\0\0" + struct.pack(">II", seq & 0xFFFFFFFF, aux & 0xFFFFFFFF) + extra
    return d.ljust(max(size, len(d)), b"\x55")


class Stream:
    """what an upload from the Amiga looked like on arrival"""

    def __init__(self):
        self.pkts = self.bytes = self.maxseq = 0
        self.first = self.last = 0.0

    def add(self, seq, n):
        now = time.perf_counter()
        if not self.pkts:
            self.first = now
        self.last = now
        self.pkts += 1
        self.bytes += n
        self.maxseq = max(self.maxseq, seq)


def blast(sock, addr, size, rate_kbit, secs):
    """paced download stream; sleeps in 1 ms steps, sends the due packets"""
    pps = rate_kbit * 1000 / 8 / size
    start = time.perf_counter()
    seq = 0
    while True:
        elapsed = time.perf_counter() - start
        if elapsed >= secs:
            break
        due = int(elapsed * pps)
        while seq < due:
            sock.sendto(pack(b"D", seq, 0, size=size), addr)
            seq += 1
        time.sleep(0.001)
    for _ in range(3):
        sock.sendto(pack(b"E", seq, 0), addr)
        time.sleep(0.01)
    return seq, time.perf_counter() - start


def serve(host="0.0.0.0", port=5201, stop=None, verbose=False):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    sock.bind((host, port))
    sock.settimeout(0.5)
    print(f"bench_server on {host}:{port}", flush=True)
    streams = {}
    while not (stop and stop.is_set()):
        try:
            data, addr = sock.recvfrom(2048)
        except socket.timeout:
            continue
        if len(data) < HDR or data[:4] != MAGIC:
            continue
        cmd = data[4:5]
        if verbose and cmd != b"D":
            print(f"{addr[0]}:{addr[1]} cmd {cmd!r} {len(data)} bytes", flush=True)
        seq, aux = struct.unpack(">II", data[8:16])
        if cmd == b"D":
            streams.setdefault(addr, Stream()).add(seq, len(data))
        elif cmd == b"E":
            st = streams.pop(addr, Stream())
            usec = int((st.last - st.first) * 1e6) if st.pkts > 1 else 0
            sock.sendto(pack(b"R", st.pkts, st.bytes, struct.pack(">II", usec, st.maxseq)), addr)
            if st.pkts:
                kbit = st.bytes * 8 / 1000 / max(st.last - st.first, 1e-6)
                print(f"{addr[0]}: upload {st.pkts} pkts {st.bytes} bytes {kbit/1000:.2f} Mbit/s")
        elif cmd == b"W":
            size, rate, secs = aux, *struct.unpack(">II", data[16:24])
            size = min(max(size, HDR), 1400)
            n, took = blast(sock, addr, size, rate, secs)
            print(f"{addr[0]}: download sent {n} pkts of {size} in {took:.2f} s "
                  f"({n*size*8/1000/took/1000:.2f} Mbit/s offered)")
        elif cmd == b"P":
            sock.sendto(b"RTWB" + b"Q" + data[5:], addr)


def selftest():
    stop = threading.Event()
    t = threading.Thread(target=serve, args=("127.0.0.1", 15201, stop), daemon=True)
    t.start()
    time.sleep(0.3)
    c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    c.settimeout(2)
    dst = ("127.0.0.1", 15201)
    # echo
    c.sendto(pack(b"P", 7, 0, size=300), dst)
    q = c.recv(2048)
    assert q[4:5] == b"Q" and struct.unpack(">I", q[8:12])[0] == 7, "echo"
    # upload
    for i in range(100):
        c.sendto(pack(b"D", i, 0, size=1000), dst)
    c.sendto(pack(b"E", 100, 0), dst)
    r = c.recv(2048)
    pkts, nbytes, usec, maxseq = struct.unpack(">IIII", r[8:24])
    assert r[4:5] == b"R" and pkts == 100 and nbytes == 100000 and maxseq == 99, (pkts, nbytes, maxseq)
    # download 8 Mbit/s for 1 s
    c.sendto(pack(b"W", 0, 1000, struct.pack(">II", 8000, 1), size=24), dst)
    got = 0
    last = 0
    c.settimeout(3)
    while True:
        d = c.recv(2048)
        if d[4:5] == b"E":
            break
        got += 1
        last = struct.unpack(">I", d[8:12])[0]
    exp = 8000 * 1000 / 8 / 1000
    assert abs(got - exp) < exp * 0.2, (got, exp)
    stop.set()
    print(f"selftest ok: echo, upload (100 pkts), download ({got} pkts, last seq {last})")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=5201)
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--verbose", action="store_true", help="log every non-data datagram")
    a = ap.parse_args()
    if a.selftest:
        selftest()
    else:
        try:
            serve(a.host, a.port, verbose=a.verbose)
        except KeyboardInterrupt:
            pass
