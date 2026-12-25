"""The T-Deck's messenger (test_lxmf/client.cpp) against stock Reticulum and LXMF. See run.sh.

    python stock.py <client program> <work folder> direct|relay

direct: stock LXMF on the other end of the pipe.
relay:  a stock transport node in between, so packets and paths go through it.
"""
import os, pathlib, signal, subprocess, sys, threading, time, traceback

import LXMF, RNS, RNS.Stamps

os.setpgrp()                                                            # all we start ends with us
CLIENT, WORK, MODE = sys.argv[1], pathlib.Path(sys.argv[2]).resolve(), sys.argv[3]
T0 = time.time()


def config(folder, transport, *interfaces):
    folder.mkdir(parents=True, exist_ok=True)
    # Gateway mode: a relay also looks for people it does not know yet.
    text = f"[reticulum]\nenable_transport = {transport}\nshare_instance = No\n[logging]\nloglevel = 2\n[interfaces]\n"
    for name, options in interfaces:
        text += f"[[{name}]]\nenabled = yes\nmode = gateway\n" + "".join(f"{k} = {v}\n" for k, v in options.items())
    (folder / "config").write_text(text)
    return str(folder)


PIPE = ("deck", {"type": "PipeInterface", "command": f"{CLIENT} {WORK}/deck {WORK}/cmd {WORK}/out", "respawn_delay": 3600})
PORT = 45170

if MODE == "relay-node":                                                # the node in between, a process of its own
    RNS.Reticulum(config(WORK / "relay", "Yes", PIPE, ("tcp", {"type": "TCPServerInterface", "listen_ip": "127.0.0.1", "listen_port": PORT})))
    while True: time.sleep(1)

passed = 0


def check(what, ok):
    global passed
    if not ok: raise SystemExit(f"FAIL  {MODE}: {what}\n" + "\n".join(lines[-20:]))
    passed += 1; print(f"ok    {MODE}: {what} ({time.time() - T0:.1f} s)", flush=True)


def until(what, test, seconds=40):
    end = time.time() + seconds
    while time.time() < end:
        got = test()
        if got: check(what, True); return got
        time.sleep(0.02)
    check(what, False)


# ---- the client: commands to it, lines from it ----
(WORK / "deck").mkdir(parents=True, exist_ok=True)
for f in ("cmd", "out"): os.mkfifo(WORK / f)
lines = []
out = open(os.open(WORK / "out", os.O_RDWR))
cmd = os.open(WORK / "cmd", os.O_RDWR)
threading.Thread(target=lambda: [lines.append(l.strip()) for l in out], daemon=True).start()


def tell(text): os.write(cmd, (text + "\n").encode())


def line(start, after=0): return next((l for l in lines[after:] if l.startswith(start)), None)


def people():
    at = len(lines); tell("people")
    while not line("end", at): time.sleep(0.01)
    return lines[at:]


def deck_sends(to, text):
    at = len(lines); tell(f"send {to.hex()} {text.encode().hex()}")
    ticket = until("the client takes the message", lambda: line("ticket", at)).split()[1]
    check("and gives it a ticket", ticket != "0")
    return ticket


# ---- stock LXMF ----
relay = None
if MODE == "relay":
    relay = subprocess.Popen([sys.executable, __file__, CLIENT, str(WORK), "relay-node"]); time.sleep(1.5)
    RNS.Reticulum(config(WORK / "stock", "No", ("tcp", {"type": "TCPClientInterface", "target_host": "127.0.0.1", "target_port": PORT})))
else:
    RNS.Reticulum(config(WORK / "stock", "No", PIPE))

inbox = []
RNS.Transport.DESTINATION_VALUE = RNS.Transport.DESTINATION_COST        # it aims higher than receivers ask


def person(name, **options):
    router = LXMF.LXMRouter(storagepath=str(WORK / name), enforce_stamps=bool(options))
    me = router.register_delivery_identity(RNS.Identity(), display_name=name, **options)
    # Stock Reticulum searches for its proof of work in Python, for up to a minute. Ours is quicker.
    me.stamp = bytes.fromhex(subprocess.check_output([CLIENT, "work", me.stamp_material().hex()], text=True))
    me.stamp_value = RNS.Stamps.stamp_value(me.stamp_material(), me.stamp)
    check(f"{name}'s proof of work", me.stamp_value >= me.target_value)
    router.register_delivery_callback(lambda m: inbox.append((name, m)))
    return router, me


try:
    deck = bytes.fromhex(until("the client starts", lambda: line("address")).split()[1])
    router, stock = person("St\u00f6ck", stamp_cost=9.5)                 # wants proof of work, and insists on it
    tell("name " + "D\u00ebck".encode().hex())
    until("it finds its proof of work", lambda: line("ready"), 100)
    until("stock Reticulum accepts its announce", lambda: RNS.Identity.recall(deck), 60)
    check("with its name", LXMF.display_name_from_app_data(RNS.Identity.recall_app_data(deck)) == "D\u00ebck")
    check("and no wish for proof of work", LXMF.stamp_cost_from_app_data(RNS.Identity.recall_app_data(deck)) is None)

    router.announce(stock.hash)
    until("the client hears the stock one", lambda: any(l.startswith("heard " + stock.hash.hex() + " " + "St\u00f6ck".encode().hex()) for l in people()), 100)
    got = people()
    check("knows how far it is", any(l.startswith("heard " + stock.hash.hex()) and l.endswith(" 2" if relay else " 1") for l in got))
    check("and learned the time", abs(int(got[0].split()[1]) - time.time()) < 60)   # stock Reticulum dates an announce before its proof of work

    texts = ["Hello from the deck \U0001F600\nsecond line", "x" * 253]
    for text in texts:
        ticket = deck_sends(stock.hash, text)
        m = until("the message arrives", lambda: next((m for n, m in inbox if m.content_as_string() == text), None))
        check("signed and with the proof of work", m.signature_validated and m.stamp_valid and m.source_hash == deck)
        check("at the right time", abs(m.timestamp - time.time()) < 60)
        until("the client knows it was delivered", lambda: line(f"delivery {ticket} delivered 1"))
    check("each arrived once", len(inbox) == 2)

    to = RNS.Destination(RNS.Identity.recall(deck), RNS.Destination.OUT, RNS.Destination.SINGLE, "lxmf", "delivery")
    for text in ("Hello deck \U0001F44B", "y" * 270):
        # As Sideband and NomadNet choose: one packet if a ratchet was announced, else over a link, which we do not answer.
        ratchet = not router.delivery_link_available(deck) and RNS.Identity.current_ratchet_id(deck) is not None
        m = LXMF.LXMessage(to, stock, text, title="", desired_method=LXMF.LXMessage.OPPORTUNISTIC if ratchet else LXMF.LXMessage.DIRECT)
        router.handle_outbound(m)
        until("a stock message arrives", lambda: line(f"message {stock.hash.hex()} {text.encode().hex()}"))
        until("and stock LXMF gets the proof", lambda: m.state == LXMF.LXMessage.DELIVERED)
        check("sent as a single packet", m.method == LXMF.LXMessage.OPPORTUNISTIC)

    RNS.Transport.path_table.pop(deck); check("the path is forgotten", not RNS.Transport.has_path(deck))
    RNS.Transport.request_path(deck)
    until("a path request brings it back", lambda: RNS.Transport.has_path(deck), 60)

    check("our ratchet is known", RNS.Identity.current_ratchet_id(deck) is not None)
    router2, quiet = person("Quiet")                                     # never announces: the client has only the address
    tell(f"add {quiet.hash.hex()}"); ticket = deck_sends(quiet.hash, "found you")
    until("the client finds someone who never announced", lambda: any(n == "Quiet" and m.content_as_string() == "found you" and m.signature_validated for n, m in inbox), 100)
    until("and gets the proof", lambda: line(f"delivery {ticket} delivered"))
    print(f"all {passed} checks passed: {MODE}", flush=True)
    code = 0
except SystemExit as e:
    print(e, flush=True); code = 1
except BaseException:
    traceback.print_exc(); code = 1
if relay: relay.kill()
signal.signal(signal.SIGTERM, lambda *_: os._exit(code))
os.killpg(0, signal.SIGTERM)
time.sleep(5)
