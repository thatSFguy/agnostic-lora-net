# PlatformIO post script for nRF52 boards that use the update loader (loader/).
#
# The application is linked for slot A (boards/nrf52840_slot_a.ld). After the .hex is
# built this script compiles the loader for the board's application start address
# (custom_loader_base: 0x26000 with SoftDevice S140 v6, 0x27000 with v7) and rewrites
# firmware.hex as one image: loader, padding, application. Everything downstream (the DFU
# package, UF2 conversion, upload) then works on the combined image without changes.
#
# The image ends with two bytes that make its CRC-16 exactly zero. The stock bootloader
# stores the CRC of a serial-DFU image and checks it at every boot; a stored value of 0
# means "no check", which is what lets the loader replace the application later.
import os, re, subprocess, sys

def crc16(data, crc=0xFFFF):                      # as crc16_compute() in the bootloader
    for b in data:
        crc = ((crc >> 8) | (crc << 8)) & 0xFFFF
        crc ^= b
        crc ^= (crc & 0xFF) >> 4
        crc ^= (crc << 12) & 0xFFFF
        crc ^= ((crc & 0xFF) << 5) & 0xFFFF
    return crc

def read_hex(path):
    mem, base = {}, 0
    for line in open(path):
        line = line.strip()
        if not line.startswith(":"): continue
        raw = bytes.fromhex(line[1:])
        n, addr, typ, data = raw[0], (raw[1] << 8) | raw[2], raw[3], raw[4:4 + raw[0]]
        if typ == 0:
            for i, b in enumerate(data): mem[base + addr + i] = b
        elif typ == 4: base = ((data[0] << 8) | data[1]) << 16
        elif typ == 2: base = ((data[0] << 8) | data[1]) << 4
    return mem

def write_hex(path, start, data):
    def rec(addr, typ, payload):
        raw = bytes([len(payload), (addr >> 8) & 0xFF, addr & 0xFF, typ]) + bytes(payload)
        return ":" + (raw + bytes([(-sum(raw)) & 0xFF])).hex().upper() + "\n"
    out, upper = [], None
    for off in range(0, len(data), 16):
        a = start + off
        if (a >> 16) != upper:
            upper = a >> 16
            out.append(rec(0, 4, [(upper >> 8) & 0xFF, upper & 0xFF]))
        out.append(rec(a & 0xFFFF, 0, data[off:off + 16]))
    out.append(":00000001FF\n")
    open(path, "w").write("".join(out))

def layout(root):
    txt = open(os.path.join(root, "loader", "layout.h")).read()
    return {k: int(v, 0) for k, v in re.findall(r"#define\s+(ALN_\w+)\s+(0x[0-9A-Fa-f]+|\d+)", txt)}

def build_loader(root, gcc, base, out_elf, penv=None):
    cmd = [gcc, "-mcpu=cortex-m4", "-mthumb", "-Os", "-ffreestanding", "-fno-tree-loop-distribute-patterns",
           "-nostdlib", "-nostartfiles", "-Wall", "-Wextra", "-Werror",
           "-Wl,--defsym=LOADER_BASE=0x%X" % base, "-T", os.path.join(root, "loader", "loader.ld"),
           os.path.join(root, "loader", "loader.c"), "-o", out_elf, "-lgcc"]
    subprocess.check_call(cmd, env=penv)
    out_bin = out_elf[:-4] + ".bin"
    subprocess.check_call([gcc[:-3] + "objcopy", "-O", "binary", out_elf, out_bin], env=penv)
    return open(out_bin, "rb").read()

def combine(root, gcc, base, hex_path, build_dir, penv=None):
    lay = layout(root)
    slot_a, slot_bytes = lay["ALN_SLOT_A"], lay["ALN_SLOT_PAGES"] * 4096
    mem = read_hex(hex_path)
    lo, hi = min(mem), max(mem) + 1
    if lo == base:
        return None                                # already combined (the action ran twice)
    if lo != slot_a: sys.exit("loader_image: application starts at 0x%X, expected slot A 0x%X" % (lo, slot_a))
    if hi - slot_a > slot_bytes - 4: sys.exit("loader_image: application is %d bytes, slot A holds %d" % (hi - slot_a, slot_bytes))
    app = bytes(mem.get(a, 0xFF) for a in range(lo, hi))
    open(os.path.join(build_dir, "app.bin"), "wb").write(app)      # what goes over the air
    loader = build_loader(root, gcc, base, os.path.join(build_dir, "loader.elf"), penv)
    if len(loader) > slot_a - base: sys.exit("loader_image: loader is %d bytes, too large" % len(loader))
    img = bytearray(loader) + b"\xFF" * (slot_a - base - len(loader)) + app
    img += b"\xFF" * ((2 - len(img)) % 4)          # total length a multiple of 4 once the CRC bytes are on
    c = crc16(img)
    img += bytes([c >> 8, c & 0xFF])
    assert crc16(img) == 0 and len(img) % 4 == 0
    write_hex(hex_path, base, bytes(img))
    return len(loader), len(app), len(img)

if __name__ != "__main__":
    Import("env")                                  # noqa: F821  (PlatformIO)
    _root = env["PROJECT_DIR"]
    _base = int(env.GetProjectOption("custom_loader_base"), 0)

    def _post(source, target, env):
        gcc = env.subst("$CC")
        r = combine(_root, gcc, _base, str(target[0]), env.subst("$BUILD_DIR"), env["ENV"])
        if r: print("loader_image: loader %d B at 0x%X + application %d B at slot A -> %d B, CRC-16 0" % (r[0], _base, r[1], r[2]))

    env.AddPostAction("$BUILD_DIR/${PROGNAME}.hex", _post)
