#!/usr/bin/env python3
# One role of a Reticulum LINK test (companion to rns_echo.py, which only covers a single
# packet + proof). The server accepts links and echoes every link packet back. The client
# waits for a path, establishes a link, sends a small and a full-size packet over it and
# reports whether both came back — exercising LINKREQUEST / LRPROOF / link DATA routing
# (the node's link pinning in `kiss auto`).
import RNS, sys, time, argparse

APP = "agnlora"; ASPECT = "link"

def server(configdir, push=0):
    RNS.Reticulum(configdir)
    dest = RNS.Destination(RNS.Identity(), RNS.Destination.IN, RNS.Destination.SINGLE, APP, ASPECT)
    def established(link):
        RNS.log("link established (server side)")
        link.set_packet_callback(lambda data, packet: (RNS.log("echoing %d B" % len(data)),
                                                       RNS.Packet(link, data).send()))
        link.set_resource_strategy(RNS.Link.ACCEPT_ALL)
        link.set_resource_concluded_callback(lambda r: RNS.log("resource concluded status=%d" % r.status))
        if push:        # send our own Resource the other way as soon as the link is up
            import os, threading
            threading.Timer(4.0, lambda: RNS.Resource(os.urandom(push), link, auto_compress=False,
                callback=lambda r: RNS.log("pushed resource status=%d" % r.status))).start()
    dest.set_link_established_callback(established)
    print("DESTHASH " + dest.hash.hex(), flush=True)
    while True:
        dest.announce(); RNS.log("announce sent"); time.sleep(45)

def client(configdir, desthash_hex, settle=0.0, sizes=(16, 380, 17), resource=0, expect_push=False):
    RNS.Reticulum(configdir)
    dh = bytes.fromhex(desthash_hex)
    t0 = time.time()
    while not RNS.Transport.has_path(dh):
        if time.time() - t0 > 120: print("RESULT no-path", flush=True); sys.exit(1)
        RNS.Transport.request_path(dh); time.sleep(3)
    print(f"path established in {time.time()-t0:.0f}s", flush=True)
    dest = RNS.Destination(RNS.Identity.recall(dh), RNS.Destination.OUT, RNS.Destination.SINGLE, APP, ASPECT)
    got = []
    t1 = time.time()
    link = RNS.Link(dest)
    link.set_packet_callback(lambda data, packet: got.append(data))
    pulled = []
    link.set_resource_strategy(RNS.Link.ACCEPT_ALL)
    link.set_resource_concluded_callback(lambda r: (pulled.append(r.status == RNS.Resource.COMPLETE),
        print(f"received resource {'ok' if r.status == RNS.Resource.COMPLETE else 'FAILED'} at {time.time()-t1:.1f}s", flush=True)))
    while link.status != RNS.Link.ACTIVE:
        if link.status == RNS.Link.CLOSED or time.time() - t1 > 90:
            print("RESULT link-failed", flush=True); sys.exit(1)
        time.sleep(0.1)
    print(f"link active in {time.time()-t1:.1f}s", flush=True)
    ok = True
    time.sleep(settle)
    for k, n in enumerate(min(x, RNS.Link.MDU) for x in sizes):
        payload = bytes((i * 7 + n + k * 31) & 0xFF for i in range(n)); t2 = time.time()
        RNS.Packet(link, payload).send()
        while payload not in got and time.time() - t2 < 25: time.sleep(0.1)
        if payload in got: print(f"link echo {n} B ok in {time.time()-t2:.1f}s", flush=True)
        else: print(f"link echo {n} B MISSING", flush=True); ok = False
    if resource:
        # A Resource is what a messenger uses for anything over one packet: a window of
        # full-size packets in flight at once, with its own requests and proofs.
        import os
        done = []; t3 = time.time()
        res = RNS.Resource(os.urandom(resource), link, callback=lambda r: done.append(r.status), auto_compress=False)
        while not done and time.time() - t3 < 600: time.sleep(0.2)
        good = bool(done) and done[0] == RNS.Resource.COMPLETE
        dt = time.time() - t3
        print(f"resource {resource} B {'ok' if good else 'FAILED'} in {dt:.1f}s ({resource/dt:.0f} B/s)", flush=True)
        ok = ok and good
    if expect_push:
        t4 = time.time()
        while not pulled and time.time() - t4 < 300: time.sleep(0.2)
        if not pulled: print("received resource MISSING", flush=True)
        ok = ok and bool(pulled) and pulled[0]
    link.teardown(); time.sleep(2)
    print("RESULT " + ("link-ok" if ok else "link-data-lost"), flush=True); sys.exit(0 if ok else 1)

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--role", required=True, choices=["server", "client"])
    ap.add_argument("--config", required=True)
    ap.add_argument("--dest")
    ap.add_argument("--settle", type=float, default=0.0, help="seconds to wait after link-up before sending")
    ap.add_argument("--sizes", default="16,380,17", help="comma-separated packet sizes to echo over the link")
    ap.add_argument("--resource", type=int, default=0, help="also send a Resource of this many bytes over the link")
    ap.add_argument("--push", type=int, default=0, help="server: send a Resource of this many bytes to each client; client: wait for one (any value)")
    a = ap.parse_args()
    server(a.config, a.push) if a.role == "server" else client(a.config, a.dest, a.settle, [int(x) for x in a.sizes.split(",")], a.resource, bool(a.push))
