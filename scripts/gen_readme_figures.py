#!/usr/bin/env python3
"""Generate the README figures in docs/img/ (plain SVG, light and dark by prefers-color-scheme).

    python3 scripts/gen_readme_figures.py

Sizes come from include/packet.h and lib/mesh/sar.h; airtimes from the LoRa formula at the
default radio settings (62.5 kHz, SF7, CR 4/5, 16-symbol preamble).
"""
import math, os

OUT = os.path.join(os.path.dirname(__file__), "..", "docs", "img")
FONT = "-apple-system,BlinkMacSystemFont,'Segoe UI',Helvetica,Arial,sans-serif"
STYLE = f"""
  .bg{{fill:#ffffff}} .t{{fill:#191919}} .s{{fill:#666666}} .rule{{stroke:#c2c2c2}} .grid{{stroke:#e7e7e7}}
  .c1{{fill:#257de0}} .c2{{fill:#f47230}} .c3{{fill:#00b894}} .c4{{fill:#f2a600}}
  .l1{{stroke:#257de0}} .l2{{stroke:#f47230}} .lm{{stroke:#c2c2c2}} .m1{{fill:#257de0}} .m2{{fill:#f47230}} .mm{{fill:#c2c2c2}}
  .box{{fill:#f9f9f9;stroke:#c2c2c2}} .spare{{fill:none;stroke:#c2c2c2;stroke-dasharray:3 3}}
  text{{font-family:{FONT};font-size:13px}} .h{{font-size:16px;font-weight:600}} .sm{{font-size:12px}} .b{{font-weight:600}}
  .on{{fill:#ffffff;font-size:12px;font-weight:600}} .on4{{fill:#0b0b0b;font-size:12px;font-weight:600}}
  @media (prefers-color-scheme: dark) {{
    .bg{{fill:#191919}} .t{{fill:#efefef}} .s{{fill:#9c9c9c}} .rule{{stroke:#474747}} .grid{{stroke:#303030}}
    .c1{{fill:#338ced}} .c2{{fill:#e76624}} .c3{{fill:#00a888}} .c4{{fill:#d28e05}}
    .l1{{stroke:#338ced}} .l2{{stroke:#e76624}} .lm{{stroke:#474747}} .m1{{fill:#338ced}} .m2{{fill:#e76624}} .mm{{fill:#474747}}
    .box{{fill:#232323;stroke:#474747}} .spare{{stroke:#474747}} .on4{{fill:#ffffff}}
  }}"""

def svg(name, w, h, title, desc, body):
    s = (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" role="img" '
         f'aria-labelledby="t d">\n<title id="t">{title}</title>\n<desc id="d">{desc}</desc>\n<style>{STYLE}\n</style>\n'
         f'<rect class="bg" width="{w}" height="{h}" rx="8"/>\n{body}\n</svg>\n')
    with open(os.path.join(OUT, name), "w") as f:
        f.write(s)

def airtime_ms(n, sf=7, bw=62500, cr=5, pre=16):
    ts = (1 << sf) * 1000.0 / bw
    sym = 8 + max(math.ceil((8 * n - 4 * sf + 28 + 16) / (4 * sf)) * cr, 0)
    return (pre + 4.25 + sym) * ts

def T(x, y, s, cls="t", anchor="start"):
    return f'<text x="{x:.1f}" y="{y:.1f}" class="{cls}" text-anchor="{anchor}">{s}</text>'

# ---- 1. roles -----------------------------------------------------------------------
def roles():
    W, H = 860, 250
    b = [T(24, 34, "Companions carry the apps; repeaters only carry packets", "t h")]
    def box(x, y, w, h, l1, l2, strong=False):
        return (f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="6" class="box" stroke-width="{2 if strong else 1}"/>'
                + T(x + w / 2, y + h / 2 - 3, l1, "t b", "middle") + T(x + w / 2, y + h / 2 + 15, l2, "s sm", "middle"))
    def link(x1, x2, y, label, cls="lm", dash=False):
        d = ' stroke-dasharray="5 4"' if dash else ""
        return (f'<line x1="{x1}" y1="{y}" x2="{x2}" y2="{y}" class="{cls}" stroke-width="2"{d}/>'
                + T((x1 + x2) / 2, y - 8, label, "s sm", "middle"))
    y = 96
    b += [box(24, y, 128, 64, "Phone", "Sideband, web client"),
          link(152, 226, y + 32, "Bluetooth"),
          box(226, y, 114, 64, "Companion", "BLE on", True),
          link(340, 390, y + 32, "LoRa", "l1", True),
          box(390, y, 106, 64, "Repeater", "solar, asleep", True),
          link(496, 546, y + 32, "LoRa", "l1", True),
          box(546, y, 114, 64, "Companion", "USB RNode", True),
          link(660, 710, y + 32, "USB"),
          box(710, y, 126, 64, "Computer", "rnsd, your app")]
    b += [T(24, 196, "The mesh nodes (heavy outline) never see inside a packet: Reticulum encrypts end to end, and the", "s"),
          T(24, 214, "mesh routes the opaque bytes. A companion looks like an RNode to its host; a repeater has no host", "s"),
          T(24, 232, "at all, sleeps between radio events, and is configured over LoRa with signed commands.", "s")]
    svg("roles.svg", W, H, "Companions and repeaters",
        "A phone reaches a companion node over Bluetooth; companions and repeaters relay over LoRa; "
        "another companion hands packets to a computer over USB.", "\n".join(b))

# ---- 2. routing ----------------------------------------------------------------------
def routing():
    W, H = 860, 360
    N = {"A": (130, 190), "B": (430, 90), "C": (430, 290), "D": (730, 190)}
    R = 24
    def seg(a, b, off, cls, mk, width):
        (x1, y1), (x2, y2) = N[a], N[b]
        dx, dy = x2 - x1, y2 - y1; L = math.hypot(dx, dy); ux, uy = dx / L, dy / L; nx, ny = -uy, ux
        sx, sy = x1 + ux * (R + 6) + nx * off, y1 + uy * (R + 6) + ny * off
        ex, ey = x2 - ux * (R + 14) + nx * off, y2 - uy * (R + 14) + ny * off
        return (f'<line x1="{sx:.1f}" y1="{sy:.1f}" x2="{ex:.1f}" y2="{ey:.1f}" class="{cls}" stroke-width="{width}" '
                f'marker-end="url(#{mk})"/>'), ((sx + ex) / 2 + nx * 14, (sy + ey) / 2 + ny * 14)
    b = ['<defs>' + "".join(
            f'<marker id="{i}" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">'
            f'<path d="M0 0L10 5L0 10z" class="{c}"/></marker>' for i, c in (("a1", "m1"), ("a2", "m2"), ("am", "mm"))) + '</defs>',
         T(24, 34, "Each direction is measured, and each direction picks its own path", "t h")]
    #        from to  q     role
    links = [("A", "B", "0.95", "f"), ("B", "D", "0.90", "f"), ("D", "C", "0.90", "r"), ("C", "A", "0.95", "r"),
             ("B", "A", "0.90", "-"), ("D", "B", "0.30", "-"), ("C", "D", "0.85", "-"), ("A", "C", "0.60", "-")]
    for a, c, q, role in links:
        cls, mk, wd = {"f": ("l1", "a1", 3), "r": ("l2", "a2", 3), "-": ("lm", "am", 1.5)}[role]
        line, (lx, ly) = seg(a, c, 9, cls, mk, wd)
        b.append(line)
        b.append(T(lx, ly + 4, q, "t sm b" if role != "-" else "s sm", "middle"))
    for k, (x, y) in N.items():
        b.append(f'<circle cx="{x}" cy="{y}" r="{R}" class="box" stroke-width="2"/>' + T(x, y + 5, k, "t b", "middle"))
    b += ['<line x1="24" y1="333" x2="54" y2="333" class="l1" stroke-width="3"/>' + T(62, 337, "A to D goes by B", "t sm"),
          '<line x1="196" y1="333" x2="226" y2="333" class="l2" stroke-width="3"/>' + T(234, 337, "D to A comes back by C: B hears D badly (0.30)", "t sm"),
          '<line x1="560" y1="333" x2="590" y2="333" class="lm" stroke-width="1.5"/>' + T(598, 337, "measured, not on these routes", "s sm"),
          T(24, 54, "Link quality from 0 to 1, one figure per direction. Values are illustrative.", "s sm")]
    svg("routing.svg", W, H, "Per-direction routing",
        "Four nodes. Every link has a separate quality figure for each direction. Traffic from A to D goes "
        "through B; the return from D to A goes through C because B receives D poorly.", "\n".join(b))

# ---- 3. frames -----------------------------------------------------------------------
def frames():
    W, H = 860, 400
    X0, PXB = 24, (860 - 48) / 255.0
    LINK, NET, SAR, CHUNK, MAXF = 4, 37, 18, 168, 255
    def bar(y, parts, h=30):
        out, x = [], X0
        for n, cls, label in parts:
            w = n * PXB
            if cls == "spare":
                out.append(f'<rect x="{x + 1:.1f}" y="{y + 0.5}" width="{w - 2:.1f}" height="{h - 1}" rx="3" class="spare"/>')
                tc = "s sm"
            else:
                out.append(f'<rect x="{x + 1:.1f}" y="{y}" width="{max(w - 2, 2):.1f}" height="{h}" rx="3" class="{cls}"/>')
                tc = "on4" if cls == "c4" else "on"
            if label and w > 40:
                out.append(T(x + w / 2, y + h / 2 + 4, label, tc, "middle"))
            x += w
        return "".join(out)
    b = [T(24, 34, "What is in a frame", "t h"),
         T(836, 34, "to scale: full width = 255 bytes, the radio's limit", "s sm", "end")]
    lg = [("c1", f"link header {LINK}"), ("c2", f"network header {NET}"), ("c3", f"fragment header {SAR}"), ("c4", "payload")]
    x = 24
    for cls, name in lg:
        b.append(f'<rect x="{x}" y="50" width="12" height="12" rx="2" class="{cls}"/>' + T(x + 18, 61, name + (" bytes" if cls != "c4" else ""), "t sm"))
        x += 44 + 7.2 * len(name) + (30 if cls != "c4" else 0)
    rows = [
        (96, "Link ACK", f"{LINK + NET} bytes, {airtime_ms(LINK + NET) / 1000:.2f} s on air",
         [(LINK, "c1", ""), (NET, "c2", "37")]),
        (170, "A packet that fits one frame", f"up to {MAXF - LINK - NET} bytes of payload, {airtime_ms(MAXF) / 1000:.2f} s at full size",
         [(LINK, "c1", ""), (NET, "c2", "37"), (MAXF - LINK - NET, "c4", f"{MAXF - LINK - NET}")]),
        (244, "One fragment of a larger packet", f"{CHUNK} bytes of payload, {LINK + NET + SAR + CHUNK} bytes and {airtime_ms(LINK + NET + SAR + CHUNK) / 1000:.2f} s on air",
         [(LINK, "c1", ""), (NET, "c2", "37"), (SAR, "c3", "18"), (CHUNK, "c4", f"{CHUNK}"), (MAXF - LINK - NET - SAR - CHUNK, "spare", "spare")]),
    ]
    for y, name, note, parts in rows:
        b.append(T(24, y - 8, name, "t b") + T(836, y - 8, note, "s sm", "end") + bar(y, parts))
    b += [f'<line x1="24" y1="300" x2="836" y2="300" class="grid"/>',
          T(24, 326, "Why 168: a 500-byte Reticulum packet is the largest a host sends.", "t b"),
          T(24, 348, "168 bytes a fragment makes it three frames (227 + 227 + 223 bytes on air). A fuller 196-byte fragment would", "s"),
          T(24, 366, "also need three; the 160 used before needed four. The spare room is left unused so each frame is shorter", "s"),
          T(24, 384, "and less exposed to interference. The headers carry 16-byte node ids, which is why they are 41 bytes.", "s")]
    svg("frames.svg", W, H, "Frame layout",
        "Byte layout of three frame types drawn to scale against the 255-byte limit: a 41-byte link acknowledgement, "
        "a single-frame packet with up to 214 bytes of payload, and a fragment with 168 bytes of payload in a 227-byte frame.",
        "\n".join(b))

# ---- 4. burst ------------------------------------------------------------------------
def burst():
    W, H = 860, 330
    F, FL = airtime_ms(227) / 1000, airtime_ms(223) / 1000
    ACK, DONE, TURN = airtime_ms(41) / 1000, airtime_ms(47) / 1000, 0.06
    X0, X1 = 24, 836
    TMAX = 4.5
    px = (X1 - X0) / TMAX
    def lane(y, seq):
        t, out = 0.0, []
        for kind, d, label in seq:
            if kind == "gap":
                t += d; continue
            cls = "c1" if kind == "tx" else "c2"
            x, w = X0 + t * px, d * px
            out.append(f'<rect x="{x + 1:.1f}" y="{y}" width="{w - 2:.1f}" height="30" rx="3" class="{cls}"/>')
            if w > 44: out.append(T(x + w / 2, y + 19, label, "on", "middle"))
            else: out.append(T(x + w / 2, y + 46, label, "s sm", "middle"))
            t += d
        return "".join(out), t
    saw = [("tx", F, "fragment 1"), ("gap", TURN, ""), ("rx", ACK, "ACK"), ("gap", TURN, ""),
           ("tx", F, "fragment 2"), ("gap", TURN, ""), ("rx", ACK, "ACK"), ("gap", TURN, ""),
           ("tx", FL, "fragment 3"), ("gap", TURN, ""), ("rx", ACK, "ACK"), ("gap", TURN, ""),
           ("rx", DONE, "done"), ("gap", TURN, ""), ("tx", ACK, "ACK")]
    bst = [("tx", F, "fragment 1"), ("tx", F, "fragment 2"), ("tx", FL, "fragment 3"), ("gap", TURN, ""),
           ("rx", ACK, "ACK"), ("gap", TURN, ""), ("rx", DONE, "done"), ("gap", TURN, ""), ("tx", ACK, "ACK")]
    l1, t1 = lane(112, saw)
    l2, t2 = lane(212, bst)
    b = [T(24, 34, "Sending a 500-byte packet to a neighbour: one acknowledgement instead of three", "t h"),
         '<rect x="24" y="50" width="12" height="12" rx="2" class="c1"/>' + T(42, 61, "sender transmits", "t sm"),
         '<rect x="170" y="50" width="12" height="12" rx="2" class="c2"/>' + T(188, 61, "receiver transmits", "t sm"),
         T(24, 100, "Every fragment acknowledged (used through a relay)", "t b") + T(X1, 100, f"{t1:.1f} s", "t b", "end"), l1,
         T(24, 200, "Burst, only the last fragment asks for an ACK (used to a direct neighbour)", "t b") + T(X1, 200, f"{t2:.1f} s", "t b", "end"), l2]
    for s in range(0, 5):
        x = X0 + s * px
        b.append(f'<line x1="{x:.1f}" y1="270" x2="{x:.1f}" y2="276" class="rule"/>' + T(x, 291, f"{s} s", "s sm", "middle" if s else "start"))
    b.append(f'<line x1="{X0}" y1="270" x2="{X1}" y2="270" class="rule"/>')
    b.append(T(24, 316, "Computed, not measured: frame airtimes at 62.5 kHz, SF7, with an assumed 60 ms turnaround. \"done\" confirms the whole packet.", "s sm"))
    svg("burst.svg", W, H, "Burst transfer timeline",
        f"Timeline of a 500-byte packet sent as three fragments. With every fragment acknowledged it takes {t1:.1f} seconds; "
        f"sent as a burst with one acknowledgement it takes {t2:.1f} seconds.", "\n".join(b))
    return t1, t2

if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    roles(); routing(); frames()
    t1, t2 = burst()
    print("wrote roles.svg routing.svg frames.svg burst.svg; stop-and-wait %.2f s, burst %.2f s" % (t1, t2))
