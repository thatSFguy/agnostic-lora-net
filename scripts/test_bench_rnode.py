#!/usr/bin/env python3
"""Tests bench_rnode.py without hardware: two simulated nodes on pseudo-terminals.

    python scripts/test_bench_rnode.py          (needs rns, pyserial; Linux)

Nodes that behave as src/main.cpp does must pass every check. Then each fault below is built
into the nodes, and exactly the checks named with it must fail: a check that cannot fail is
worth nothing. The simulation knows the rules of `kiss auto`, not the radio.
"""
import concurrent.futures, contextlib, hashlib, io, os, pty, re, sys, threading, time, tty

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench_rnode as bench

FAULTS = {
    "none": [],
    "other firmware": ["same firmware"],
    "alone": ["hear a neighbour"],
    "no handshake": ["answer as an RNode"],
    "announces lost": ["announce from A reaches"],
    "announce changed": ["announce from A reaches"],
    "no signal frames": ["signal strength"],
    "no hops": ["signal strength"],
    "announces not learned": ["packet for B's", "its proof", "link request", "link proof", "link packet A", "link packet B", "in one piece, A", "in one piece, B"],
    "no reverse route": ["its proof"],
    "links not pinned": ["link proof", "link packet A", "link packet B"],
    "link id over all": ["link proof", "link packet A", "link packet B"],
    "fragments lost": ["in one piece, A", "in one piece, B", "-byte announce reaches", "stored announce"],
    "no path requests": ["path request"],
    "256-byte limit": ["-byte announce reaches", "stored announce"],
    "no replay": ["stored announce"],
    "echo": ["announces back"],
    "repeats sent": ["delivered again", "counters"],
    "unknown broadcast": ["unknown destination"],
    "no size limit": ["over the 500-byte", "counters"],
    "pin ignored": ["pinned"],
}


class Sim:
    """One node: the console, the RNode side and the routing rules."""
    def __init__(self, nid, fault):
        self.fd, slave = pty.openpty(); tty.setraw(self.fd); tty.setraw(slave)
        self.port, self.keep = os.ttyname(slave), slave
        self.id, self.fault, self.peer = nid, fault, None
        self.mode, self.dst, self.kiss = "auto", None, True          # persisted setting, pinned node, in KISS now
        self.radio, self.buf, self.line = 0, None, b""
        self.sent = self.dup = self.lost = 0
        self.clear()
        threading.Thread(target=self.serve, daemon=True).start()

    def clear(self): self.where, self.links, self.back, self.seen, self.store = set(), set(), set(), set(), {}

    def out(self, b): os.write(self.fd, b)

    def serve(self):
        tail = b""
        while True:
            try: data = os.read(self.fd, 4096)
            except OSError: return
            for c in data:
                if self.kiss: self.feed(c); continue
                tail = (tail + bytes([c]))[-3:]
                if tail == b"\xc0\x08\x73": self.kiss = self.mode != "off"; self.buf = bytearray(b"\x08\x73"); continue
                if c in b"\r\n":
                    if self.line.strip(b"\xc0\xff"): self.console(self.line.decode("latin1"))
                    self.line = b""
                else: self.line += bytes([c])

    def feed(self, c):
        if c != 0xC0:
            if self.buf is not None: self.buf.append(c)
            return
        f, self.buf = self.buf, bytearray()
        if not f: return
        f = bytes(f).replace(b"\xdb\xdc", b"\xc0").replace(b"\xdb\xdd", b"\xdb")
        cmd, body = f[0], f[1:]
        if cmd == 0xFF: self.kiss, self.buf = False, None; self.out(b"KISS: returned to console\r\n")
        elif cmd == 0x08 and self.fault != "no handshake": self.out(bench.kiss(0x08, b"\x46"))
        elif cmd == 0x06:
            was, self.radio = self.radio, body[0]
            if body[0] and not was and self.fault != "no replay":
                for p in list(self.store.values()): self.host(p)
        elif cmd == 0x00: self.from_host(body)

    def console(self, line):
        self.out(b"> " + line.encode() + b"\r\n")
        w = line.split()
        if w == ["info"]:
            fw = "1.0-" + self.id[:2] if self.fault == "other firmware" else "1.0"
            self.out(b"fw %s  built today\r\nboard Simulated\r\nnode %s  neighbors=%d routes=2 blocked=0  role=router  name=x\r\n" % (fw.encode(), self.id.encode(), self.fault != "alone"))
        elif w == ["rns"]: self.out(b"[rns] mode=auto bindings=0\r\n[rns] fanout hosts=1 queued=0 credit=-12ms sent=%d copies=%d dup=%d replaced=0 lost=%d\r\n" % (self.sent, self.sent, self.dup, self.lost))
        elif w == ["kiss"]: self.out(b"kiss %s dst=%s (paused while this USB port is open)\r\n" % (b"off" if self.mode == "off" else b"on", b"auto" if self.mode == "auto" else (self.dst or "0" * 32).encode()))
        elif w[0] == "kiss":
            self.mode = w[1] if w[1] in ("auto", "off") else "pin"; self.dst = w[1] if self.mode == "pin" else None
            if self.mode == "auto": self.clear()
            self.out(b"KISS (persisted)\r\n"); self.kiss, self.buf = self.mode != "off", None

    def from_host(self, p):
        kind, dtype, dest = p[0] & 3, p[0] >> 2 & 3, p[2:18]
        if self.mode == "pin":
            if self.fault != "pin ignored": self.air(p)
            return
        if kind == 1 or dtype == 2:                                   # fan-out
            h = bench.pkt_hash(p)
            if len(p) > 500 and self.fault != "no size limit": self.lost += 1; return
            if h in self.seen and self.fault != "repeats sent": self.dup += 1; return
            self.seen.add(h); self.sent += 1
            if self.fault == "echo": self.host(p)
            if dtype == 2 and self.fault == "no path requests": return
            if kind == 1 and (self.fault == "announces lost" or (self.fault == "256-byte limit" and len(p) > 256)): return
            if self.fault == "announce changed": p = p[:-1] + bytes([p[-1] ^ 1])
        elif dest not in (self.links if dtype == 3 else self.where) and not (kind == 3 and dest in self.back) and self.fault != "unknown broadcast": return
        if kind == 2 and self.fault != "links not pinned": self.links.add((bench.pkt_hash if self.fault == "link id over all" else bench.link_id)(p))
        self.air(p)

    def air(self, p):
        if len(p) > 230 and self.fault == "fragments lost": return
        threading.Timer(0.01, self.peer.from_mesh, [p]).start()

    def from_mesh(self, p):
        kind, dtype, dest = p[0] & 3, p[0] >> 2 & 3, p[2:18]
        if kind == 1: self.store[dest] = p
        if kind == 1 and self.fault != "announces not learned": self.where.add(dest)
        if kind == 2 and self.fault != "links not pinned": self.links.add((bench.pkt_hash if self.fault == "link id over all" else bench.link_id)(p))
        if kind == 0 and dtype == 0 and self.fault != "no reverse route": self.back.add(bench.pkt_hash(p))
        if self.radio: self.host(p)

    def host(self, p):
        sig = b"" if self.fault == "no signal frames" else bench.kiss(0x23, b"\x60") + bench.kiss(0x24, b"\x20") + (b"" if self.fault == "no hops" else bench.kiss(0xE1, b"\x01"))
        self.out(sig + bench.kiss(0, p))


def one(fault):
    """Runs the whole bench against nodes with this fault. Returns what is wrong with it."""
    bench.T_FANOUT, bench.T_UNICAST, bench.T_QUIET, bench.PACE = 0.8, 0.8, 0.5, 0.15
    a, b = Sim("A1" * 16, fault), Sim("B2" * 16, fault); a.peer, b.peer = b, a
    a.mode, a.kiss = "off", False                                     # the setting must be put back
    out = io.StringIO(); sys.argv = ["bench", a.port, b.port]
    with contextlib.redirect_stdout(out): code = bench.main()
    failed, want = [n for n, ok in bench.results if not ok], FAULTS[fault]
    problems = ["not noticed: " + w for w in want if not any(re.search(w, f) for f in failed)]
    problems += ["failed without a reason: " + f for f in failed if not any(re.search(w, f) for w in want)]
    if code != bool(want): problems.append("exit code %s" % code)
    if (a.mode, b.mode) != ("off", "auto"): problems.append("KISS setting not put back: %s, %s" % (a.mode, b.mode))
    if not want and len(bench.results) < 22: problems.append("only %d checks ran" % len(bench.results))
    return problems, out.getvalue()


if __name__ == "__main__":
    bad = 0
    with concurrent.futures.ProcessPoolExecutor(max_workers=8, max_tasks_per_child=1) as pool:
        for fault, (problems, text) in zip(FAULTS, pool.map(one, FAULTS)):
            print("%s  %s" % ("FAIL" if problems else "ok  ", "nodes without a fault pass everything" if fault == "none" else "noticed: " + fault))
            if problems: bad += 1; print("\n".join("        " + p for p in problems) + "\n" + text)
    print("%d of %d as expected" % (len(FAULTS) - bad, len(FAULTS)))
    sys.exit(bad != 0)
