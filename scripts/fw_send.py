#!/usr/bin/env python3
"""Send a firmware image to a node over the mesh, through a node on USB.

    python3 scripts/fw_send.py <port of the gateway node> <target node id> <app.bin> --key <seed file>
                               [--no-install] [--counter N]

app.bin is the application image from the build folder (.pio/build/<env>/app.bin).
The key file holds the controller key's 32-byte Ed25519 seed as 64 hex characters; the
target must hold the matching public key (`ctrlkey`). Steps:

  1. a signed manifest (image size and blake2b-224) tells the target to erase its slot;
  2. chunks are sent one at a time; the target is asked what it is missing and those are
     sent again until it reports the image complete with a matching hash;
  3. a signed install command makes it swap to the new image and restart.

The gateway node must not be in RNode mode while this runs (the tool pauses it).
"""
import argparse, hashlib, struct, sys, time, serial
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

CHUNK = 192
STATE = {0: "idle", 1: "preparing", 2: "receiving", 3: "staged", 4: "bad hash"}

def signed_set(sk, target, key, val, counter):
    u = bytes([2, 7]) + target + bytes([key]) + val.ljust(32, b"\0") + struct.pack("<I", counter)
    return "ctrlsend " + (u + sk.sign(b"AGN-CTRL-1" + u)).hex()

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port"); ap.add_argument("target"); ap.add_argument("image")
    ap.add_argument("--key", required=True); ap.add_argument("--no-install", action="store_true")
    ap.add_argument("--counter", type=int, default=int(time.time()) & 0x7FFFFFFF)
    a = ap.parse_args()
    img = open(a.image, "rb").read()
    digest = hashlib.blake2b(img, digest_size=28).digest()
    sk = Ed25519PrivateKey.from_private_bytes(bytes.fromhex(open(a.key).read().strip()))
    tgt = bytes.fromhex(a.target); assert len(tgt) == 16
    total = (len(img) + CHUNK - 1) // CHUNK

    s = serial.Serial(a.port, 115200, timeout=0.2); s.dtr = True; time.sleep(0.4)
    s.write(b"\xc0\xff\xc0\n"); time.sleep(0.5); s.reset_input_buffer()

    def lines(seconds):
        end = time.time() + seconds
        while time.time() < end:
            r = s.readline().decode(errors="replace").strip()
            if r: yield r

    def query():
        for _ in range(8):
            s.write(("fwquery %s\n" % a.target).encode())
            for r in lines(12):
                if r.startswith("[fwx] " + a.target.upper()):
                    f = dict(p.split("=", 1) for p in r.split()[2:])
                    have, tot = (int(x) for x in f["have"].split("/"))
                    miss = [tuple(int(x) for x in m.split("+")) for m in f.get("missing", "").split(",") if m]
                    return int(f["state"]), have, tot, miss
        sys.exit("no status from the target")

    def send(idx):
        line = ("fwsend %s %d %s\n" % (a.target, idx, img[idx * CHUNK:(idx + 1) * CHUNK].hex())).encode()
        while True:
            s.write(line)
            for r in lines(3):
                if r == "ok %d" % idx: return
                if r == "busy": break
            time.sleep(0.05)

    print("image %d bytes, %d chunks, blake2b-224 %s" % (len(img), total, digest.hex()))
    s.write((signed_set(sk, tgt, 8, struct.pack("<I", len(img)) + digest, a.counter) + "\n").encode())
    for r in lines(4):
        if r.startswith("[ctrl]"): print(" ", r)
    t0 = time.time(); sent = 0; rounds = 0
    while True:
        state, have, tot, miss = query()
        el = time.time() - t0
        print("%6.0f s  target %s, has %d/%d, sent %d" % (el, STATE.get(state, state), have, tot, sent))
        if state == 3: break
        if state == 4: sys.exit("the target has a complete image with the wrong hash; send again to restart")
        if state in (0, 1): time.sleep(3); continue
        if tot != total: sys.exit("the target is receiving a different image")
        rounds += 1
        for start, count in miss:
            for idx in range(start, start + count):
                send(idx); sent += 1
                if sent % 100 == 0:
                    print("%6.0f s  sent %d (%.0f bytes/s)" % (time.time() - t0, sent, sent * CHUNK / (time.time() - t0)))
    el = time.time() - t0
    print("staged in %.0f s: %d chunks sent for %d (%d extra), %d rounds, %.0f bytes/s" %
          (el, sent, total, sent - total, rounds, len(img) / el))
    if not a.no_install:
        s.write((signed_set(sk, tgt, 9, digest, a.counter + 1) + "\n").encode())
        for r in lines(8):
            if r.startswith("[ctrl]"): print(" ", r)
        print("install command sent")

if __name__ == "__main__":
    main()
