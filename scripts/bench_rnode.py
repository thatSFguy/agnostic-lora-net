#!/usr/bin/env python3
# bench_rnode.py: regression test for the app <-> mesh handoff in RNode mode (`kiss auto`).
#
# Two nodes on USB, in radio range of each other, both set up as companions (`kiss auto`).
# The script plays the Reticulum app on both: it speaks the RNode host protocol on each port
# and sends hand-built Reticulum packets, so every byte that comes out of the other node can
# be compared with what went in. No Reticulum stack runs; RNS is imported only to sign the
# announces (the nodes verify them).
#
#   .venv-rns/bin/python scripts/bench_rnode.py /dev/ttyACM1 /dev/ttyACM2      (needs rns, pyserial)
#
# scripts/test_bench_rnode.py tests this script itself, with simulated nodes.
#
# What it covers (src/main.cpp: rns_host_send, rns_fanout_tick, kiss_host_write,
# rns_replay_tick, the tunnel receive path; lib/mesh: rns_edge, rns_fanout, rns_targets,
# rns_replay, rnode, kiss, sar):
#   handshake, announce fan-out, signal frames, long announces, oversize drop, duplicate
#   drop, path requests, unicast by destination, drop of unknown destinations, proofs back
#   along the reverse route, links in both directions, fragmented packets, replay to a host
#   that connects later, and a node pinned to one other node (`kiss <id>`).
# Not covered: a host on Bluetooth, the binary `tunnel` mode, more than one hop.
#
# It starts with `kiss auto` on both consoles, which empties what the nodes have learned, and
# puts the KISS setting back at the end. A phone connected to either node loses its connection
# state for the run. About a minute after a restart of both nodes; up to ten if they sent
# announces shortly before, because fan-out waits for the airtime budget.
import hashlib, os, struct, sys, threading, time

import serial
import RNS

FEND, FESC, TFEND, TFESC = 0xC0, 0xDB, 0xDC, 0xDD
CMD_DATA, CMD_RSSI, CMD_SNR, CMD_HOPS = 0x00, 0x23, 0x24, 0xE1
T_FANOUT = 200          # s to wait for something released under the airtime budget
T_UNICAST = 25          # s to wait for a routed packet
T_QUIET = 5             # s to listen for something that must not come
PACE = 1.0              # scales the fixed pauses; the simulation shortens them


def pause(s): time.sleep(s * PACE)


def kiss(cmd, data=b""):
    return bytes([FEND, cmd]) + data.replace(b"\xdb", b"\xdb\xdd").replace(b"\xc0", b"\xdb\xdc") + bytes([FEND])


class Node:
    def __init__(self, port):
        self.port, self.ser, self.rx, self.lock, self.run = port, None, [], threading.Lock(), False
        self.id = self.fw = self.was = None
        self.neighbors = 0

    # --- console (pauses RNode mode until the port has been closed for 1.5 s) ---
    def console(self, cmds, wait=1.2):
        self.close()
        s = serial.Serial(self.port, 115200, timeout=0.1)
        pause(0.3); s.write(b"\xc0\xff\xc0\n"); pause(0.6); s.reset_input_buffer()
        out = ""
        for c in cmds:
            s.write(c.encode() + b"\r\n"); t = time.time()
            while time.time() - t < wait * PACE: out += s.read(4096).decode("latin1")
        s.close(); pause(2.5)
        return out

    def counters(self):
        for l in self.console(["rns"]).splitlines():
            if l.startswith("[rns] fanout "):
                return {k: int(v.rstrip("ms")) for k, v in (p.split("=") for p in l.split()[2:])}
        sys.exit("no `rns` answer from " + self.port)

    def look(self):
        """Who is this, and how is it set up? Then into `kiss auto`."""
        out = self.console(["info", "kiss", "kiss auto"])
        for l in out.splitlines():
            if l.startswith("fw "): self.fw = l.split()[1]
            if l.startswith("node "): self.id, self.neighbors = l.split()[1], int(l.split("neighbors=")[1].split()[0])
            if l.startswith("kiss ") and "dst=" in l:
                self.was = "off" if l.startswith("kiss off") else l.split("dst=")[1].split()[0]
        if not self.id: sys.exit("no answer from the console on " + self.port)
        if not self.was: sys.exit("could not read the KISS setting on " + self.port)
        print("node %s  fw %s  neighbors %d  kiss %s  on %s" % (self.id, self.fw, self.neighbors, self.was, self.port), flush=True)

    # --- RNode host ---
    def open(self):
        self.ser = serial.Serial(self.port, 115200, timeout=0.1)
        self.run = True
        threading.Thread(target=self._reader, daemon=True).start()
        pause(0.4)
        self.ser.write(kiss(0x08, b"\x73") + kiss(0x50, b"\0") + kiss(0x48, b"\0") + kiss(0x49, b"\0"))
        pause(0.5)
        for c, d in ((1, struct.pack(">I", 904375000)), (2, struct.pack(">I", 250000)), (3, b"\x16"),
                     (4, b"\x0a"), (5, b"\x05")):
            self.ser.write(kiss(c, d)); pause(0.1)
        self.radio(True)

    def radio(self, on):
        self.ser.write(kiss(0x06, b"\x01" if on else b"\x00")); pause(0.3)

    def close(self):
        self.run = False
        if self.ser:
            pause(0.2)
            try: self.ser.close()
            except Exception: pass
            self.ser = None

    def send(self, pkt):
        self.ser.write(kiss(CMD_DATA, pkt))

    def _reader(self):
        buf, frame, esc, infr = b"", bytearray(), False, False
        sig = {}
        ser = self.ser
        while self.run:
            try: buf = ser.read(512)
            except Exception: return
            for b in buf:
                if b == FEND:
                    if infr and frame:
                        cmd, body = frame[0], bytes(frame[1:])
                        if cmd == CMD_RSSI and body: sig["rssi"] = body[0] - 157
                        elif cmd == CMD_SNR and body: sig["snr"] = struct.unpack("b", body[:1])[0] / 4
                        elif cmd == CMD_HOPS and body: sig["hops"] = body[0]
                        elif cmd == CMD_DATA:
                            with self.lock: self.rx.append((body, sig, time.time()))
                            sig = {}
                        elif cmd == 0x08:
                            with self.lock: self.rx.append((b"DETECT" + body, {}, time.time()))
                    frame, infr, esc = bytearray(), True, False
                elif infr:
                    if b == FESC: esc = True
                    elif esc: frame.append({TFEND: FEND, TFESC: FESC}.get(b, b)); esc = False
                    else: frame.append(b)

    def expect(self, pkt, timeout):
        """Wait for exactly `pkt` as a data frame. Returns its signal dict, or None."""
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                for i, (body, sig, _) in enumerate(self.rx):
                    if body == pkt:
                        del self.rx[i]
                        return sig or {"none": True}
            time.sleep(0.02)
        return None

    def got(self, pkt):
        with self.lock: return any(body == pkt for body, _, _ in self.rx)


# --- Reticulum packets, built by hand ---
class App:
    def __init__(self, name):
        self.idn = RNS.Identity()
        self.name_hash = hashlib.sha256(("agnlora.bench." + name).encode()).digest()[:10]
        self.dest = hashlib.sha256(self.name_hash + self.idn.hash).digest()[:16]

    def announce(self, app_data=b"bench"):
        rnd = os.urandom(5) + int(time.time()).to_bytes(5, "big")
        pub = self.idn.get_public_key()
        sig = self.idn.sign(self.dest + pub + self.name_hash + rnd + app_data)
        return bytes([0x01, 0]) + self.dest + b"\0" + pub + self.name_hash + rnd + sig + app_data


PATH_REQ_DEST = RNS.Destination.hash(None, "rnstransport", "path", "request")
def path_request():   return bytes([0x08, 0]) + PATH_REQ_DEST + b"\0" + os.urandom(32) + b"\xc1\0" + os.urandom(14)   # with room for a stamp, as since RNS 1.6
def data_to(dest, n): return bytes([0x00, 0]) + dest + b"\0" + os.urandom(n)
def linkreq(dest):    return bytes([0x02, 0]) + dest + b"\0" + os.urandom(64) + b"\x20\x01\xf4"   # keys, then mode and MTU
def lrproof(link):    return bytes([0x0F, 0]) + link + b"\xff" + os.urandom(99)
def link_data(link, n): return bytes([0x0C, 0]) + link + b"\0" + os.urandom(n)
def proof_for(pkt):   return bytes([0x03, 0]) + pkt_hash(pkt) + b"\0" + os.urandom(64)
def link_id(lr):       return pkt_hash(lr[:19 + 64])               # mode and MTU do not count
def pkt_hash(pkt):    return hashlib.sha256(bytes([pkt[0] & 0x0F]) + pkt[2:]).digest()[:16]


T0 = time.time()
results = []
def check(name, ok, note=""):
    results.append((name, bool(ok)))
    print("%s  %5.1fs  %s%s" % ("PASS" if ok else "FAIL", time.time() - T0, name, "   " + note if note else ""), flush=True)
    return ok


def need(name, ok, note=""):
    """A check the rest depends on: without it every later one would only wait in vain."""
    if not check(name, ok, note): raise Stop(name)


class Stop(Exception): pass


def run(a, b):
    need("both nodes run the same firmware", a.fw == b.fw, "%s / %s" % (a.fw, b.fw))
    need("both nodes hear a neighbour", a.neighbors and b.neighbors)
    c0 = a.counters()
    print("A's fan-out credit at start: %s ms" % c0["credit"], flush=True)

    a.open(); b.open()
    need("both nodes answer as an RNode",
         a.expect(b"DETECT\x46", 3) is not None and b.expect(b"DETECT\x46", 3) is not None)
    A, B = App("a"), App("b")

    # 1. announce fan-out, with the signal frames a real RNode sends
    an1 = A.announce()
    a.send(an1)
    sig = b.expect(an1, T_FANOUT)
    need("announce from A reaches B's app unchanged", sig is not None, "%d B" % len(an1))
    check("signal strength, SNR and mesh hops come with it",
          "rssi" in sig and "snr" in sig and sig.get("hops", 0) >= 1, str(sig))

    # 2. the same announce again: dropped (checked at the end)
    a.send(an1)

    # 3. B announces: A learns where B's app is
    bn1 = B.announce()
    b.send(bn1)
    need("announce from B reaches A's app", a.expect(bn1, T_FANOUT) is not None)

    # 4. unicast by destination, and the proof back along the reverse route
    d1 = data_to(B.dest, 40)
    a.send(d1)
    check("packet for B's destination reaches B", b.expect(d1, T_UNICAST) is not None)
    p1 = proof_for(d1)
    b.send(p1)
    check("its proof finds the way back to A", a.expect(p1, T_UNICAST) is not None)

    # 5. unknown destination: dropped, not broadcast (checked at the end)
    dx = data_to(os.urandom(16), 40)
    a.send(dx)

    # 6. a link, both directions
    lr = linkreq(B.dest); link = link_id(lr)
    a.send(lr)
    check("link request reaches B", b.expect(lr, T_UNICAST) is not None)
    lp = lrproof(link); b.send(lp)
    check("link proof reaches A", a.expect(lp, T_UNICAST) is not None)
    l1 = link_data(link, 60); a.send(l1)
    check("link packet A to B", b.expect(l1, T_UNICAST) is not None)
    l2 = link_data(link, 60); b.send(l2)
    check("link packet B to A", a.expect(l2, T_UNICAST) is not None)

    # 7. a packet too long for one radio frame (sent as fragments), each way
    for x, y, app, way in ((a, b, B, "A to B"), (b, a, A, "B to A")):
        d2 = data_to(app.dest, 440)
        x.send(d2)
        check("%d-byte packet in one piece, %s" % (len(d2), way), y.expect(d2, T_UNICAST + 20 * PACE) is not None)

    # 8. path request (a broadcast)
    pr = path_request()
    a.send(pr)
    check("path request from A reaches B", b.expect(pr, T_FANOUT) is not None)

    # 9. announce longer than 256 bytes (dropped before 0.18.0-83), and one over the MTU
    an3 = A.announce(b"x" * 400)
    a.send(an3)
    an2 = A.announce(b"n" * 200)
    a.send(an2)
    check("%d-byte announce reaches B" % len(an2), b.expect(an2, T_FANOUT) is not None)

    # 10. replay: B's app turns its radio off and on again and gets A's latest announce, only
    b.radio(False); pause(1.0)
    with b.lock: old, b.rx = b.rx, []
    b.radio(True)
    check("B's app gets A's stored announce when it reconnects", b.expect(an2, 6) is not None)

    # what must not have come, after some time for it to come
    time.sleep(T_QUIET)
    with b.lock: late = b.rx + old
    came = lambda pkt: any(body == pkt for body, _, _ in late)
    check("A's own app did not get its announces back", not a.got(an1) and not a.got(an2))
    # (only before the reconnect: a replay may bring it, rightly, if the newer one was lost)
    check("the repeated announce was not delivered again", all(body != an1 for body, _, _ in old))
    check("packet for an unknown destination was not delivered", not came(dx))
    check("%d-byte announce (over the 500-byte MTU) was not delivered" % len(an3), not came(an3))

    a.close(); pause(0.5)
    c1 = a.counters()
    d = {k: c1[k] - c0[k] for k in ("sent", "dup", "lost")}
    check("A's counters: 3 released, 1 repeat, 1 too long", d == {"sent": 3, "dup": 1, "lost": 1}, str(d))

    # 11. A pinned to B: everything goes to B, whatever its destination
    a.console(["kiss " + b.id]); a.open()
    dp = data_to(os.urandom(16), 50)
    a.send(dp)
    check("a node pinned with `kiss <id>` sends everything there", b.expect(dp, T_UNICAST) is not None)


def main():
    global T0
    if len(sys.argv) != 3: sys.exit("usage: bench_rnode.py <port A> <port B>")
    T0 = time.time(); results.clear()
    a, b = Node(sys.argv[1]), Node(sys.argv[2])
    stopped = None
    try:
        a.look(); b.look()
        try: run(a, b)
        except Stop as e: stopped = e
    finally:
        for n in (a, b):                                    # as it was before
            if n.was: n.console(["kiss " + n.was])
    bad = sum(not ok for _, ok in results)
    print("\n%d of %d passed%s" % (len(results) - bad, len(results), "; stopped at: %s" % stopped if stopped else ""))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
