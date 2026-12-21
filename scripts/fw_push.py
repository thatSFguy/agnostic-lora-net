#!/usr/bin/env python3
"""Bench tool: stage a firmware image into a node's slot B over USB and install it.

    python3 scripts/fw_push.py /dev/ttyACM0 .pio/build/generic-promicro-nrf52840/app.bin [--no-install]

The image is app.bin from the build folder (the application alone, without the loader).
Over the air the same `fw put` / `fw install` steps will be driven by the mesh.
"""
import sys, time, zlib, serial

def main():
    port, path = sys.argv[1], sys.argv[2]
    img = open(path, "rb").read()
    crc = zlib.crc32(img) & 0xFFFFFFFF
    s = serial.Serial(port, 115200, timeout=2); s.dtr = True; time.sleep(0.4)
    s.write(b"\xc0\xff\xc0\n"); time.sleep(0.5); s.reset_input_buffer()      # leave RNode mode if it is on

    def cmd(line, want, tries=3):
        for _ in range(tries):
            s.write((line + "\n").encode())
            end = time.time() + 4
            while time.time() < end:
                r = s.readline().decode(errors="replace").strip()
                if r.startswith(want): return r
                if r.startswith("err"): break
        sys.exit("no reply to: " + line[:40])

    print(cmd("fw", "fw running"))
    t0 = time.time(); step = 96
    for off in range(0, len(img), step):
        cmd("fw put %d %s" % (off, img[off:off + step].hex()), "ok %d" % off)
        if off % (step * 400) == 0: print("  %d / %d" % (off, len(img)))
    print("staged %d bytes in %.0f s" % (len(img), time.time() - t0))
    r = cmd("fw crc %d" % len(img), "fw staged")
    print(r, "(want %08X)" % crc)
    if ("%08X" % crc) not in r: sys.exit("staged image does not match")
    if "--no-install" not in sys.argv:
        print(cmd("fw install %d %08X" % (len(img), crc), "[fw] install"))

if __name__ == "__main__":
    main()
