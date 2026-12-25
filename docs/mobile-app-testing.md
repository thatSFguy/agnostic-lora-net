# Mobile-app test procedure (BLE → agnostic-LoRa-Net)

How to bring up and validate a Reticulum phone app (Sideband, the Reticulum web client, any
app with an RNode BLE transport) that uses the mesh over **BLE**. The app connects to the
node as a BLE RNode and needs no code of its own for this mesh.

Read alongside: [`reticulum.md`](reticulum.md) (RNode mode), [`remote-config.md`](remote-config.md)
(BLE PIN), and [`identity-vs-locator.md`](identity-vs-locator.md) (addressing).

---

## 0. Hardware prep (once)

1. Flash the node(s) the phone(s) will attach to: `rak-4631-nrf52840.uf2` / `seeed-xiaowio-nrf52840.uf2`.
2. Enable BLE + set a PIN — the web page (`web/index.html`) over USB (Connect → Enable BLE → note PIN),
   or console `ble on` + `blepin <6 digits>`.
3. Pair the phone with the node in the OS Bluetooth settings using that PIN. The node
   advertises as `RNode <node name>`, or `RNode` and the first 4 hex of its id if unnamed
   (`ALN-…` while RNode mode is off).
4. Confirm the mesh is up: each node's heartbeat shows `nbrs>=1 routes>=…`.

---

## 1. Connect the app

1. Flash the node, then from the USB console: `ble on`, note the PIN (`blepin`), and
   `kiss auto` (persisted). The node now advertises as `RNode <node name>`, or the first 4 hex of its id if unnamed.
2. Pair the phone with the node in the OS Bluetooth settings using the PIN.
3. In the app, pick the RNode. For the Reticulum web client
   (https://thatsfguy.github.io/reticulum-webclient/) connect over Web Bluetooth to a
   node with BLE enabled.
4. Confirm with the node's `rns` console command that it has learned destinations once
   announces arrive. Then run the tests in §2.

Only one BLE client per node, and a BLE host that has completed the RNode handshake takes
delivery from a USB host.

---

## 2. Tests (run in order: each builds on the last)

### Test 1: BLE link survives LoRa traffic
Connect the phone over BLE. Drive mesh traffic (another node sending, or `send`). Watch the
node heartbeat: `[ble] … connected=1` stays up *through* `[TX]` lines.
**Pass:** BLE stays connected during sustained LoRa TX/RX.

### Test 2: phone to a desktop peer
1. Attach a second node over USB, set `kiss auto`, and run `rnsd` on the host with an
   `RNodeInterface` on its port ([`reticulum.md`](reticulum.md) §2). Run
   `scripts/rns_echo.py --role server --config <rns config dir>` there.
2. Phone: connect to its own node as a BLE RNode (§1) and let announces propagate.
3. From the phone, send a message or probe to the desktop destination.

**Pass:** delivered, with the cryptographic proof coming back.

### Test 3: phone to phone over the mesh
Two phones, each paired to its own node. Send an LXMF message from phone A to phone B.
**Pass:** the message arrives at phone B; a reply round-trips.

---

## 3. Troubleshooting

| Symptom | Likely cause | Fix |
|---|---|---|
| The app does not find the RNode | RNode mode or Bluetooth is off | `kiss auto`, `ble on` |
| BLE won't pair | node not advertising, or wrong PIN | `ble on`; re-read the PIN (`blepin`, or the web page) |
| Delivered packets don't reach the phone | a second BLE client is connected | one BLE client per node |
| No path to a peer | its announce has not been heard yet | announce again from the peer; check `rns` on the node's console |
| Works on the bench, flaky in the field | channel contention or a weak link | check `status` for RSSI and SNR; retry |
