# Connecting Reticulum to a node

The goal of RLM (Reticulum LoRa Mesh) is to carry [Reticulum](https://reticulum.network) over LoRa.
A node with RNode mode on presents itself to the host as a stock RNode, so Reticulum,
Sideband, MeshChat and the Reticulum web client use it unmodified, over USB or Bluetooth.
There is no bridge to run and no custom interface to install.

The mesh does the routing (multi-hop, with acknowledgement and retry on every hop); the
host just sees an RNode. Reticulum supplies the encryption, the addressing and the
end-to-end reliability.

## 1. Turn it on

From the node's console (USB serial or BLE console):

```
kiss auto        # persisted; the node boots into RNode mode
kiss             # show the current setting
kiss off         # back to the normal console (persisted)
```

In `kiss auto` the node reads each Reticulum packet's header and routes it by
destination: unicast to the node a destination was learned from, link traffic to the
node that sent the LINKREQUEST, proofs back along the reverse route. Announces and
plain packets are sent by unicast to every node that has sent Reticulum traffic
and to one other node in turn, under an airtime budget, and
the latest announces are replayed to a host that connects later. The console command
`rns` shows what the node has learned. The mesh's own radio settings stay in force.

Ahead of each packet the node reports RSSI and SNR, as a stock RNode does. They are for the
last radio hop: for a relayed packet that is the relay nearest to you, not the sender. A packet
that came in several fragments has the values of the last one to arrive.

It also sends one frame of our own, command `0xE1`, with one byte: the number of radio hops the
packet took, 1 when it was heard from its origin. RNS skips commands it does not know. This is
not the RNS hop count. RNS sees the mesh as a single link, and a packet whose RNS hop count
included our relays would be dropped or misdirected.

While KISS mode is on, USB console text is silenced (the host must see only KISS
frames). To get the USB console back send KISS command `0xFF`; RNode mode resumes when the port is
closed or the node restarts;
`kiss off` over the BLE console clears the persisted setting.

## 2. USB: `rnsd` or any Reticulum app on the host

Add an `RNodeInterface` to `~/.reticulum/config`:

```ini
[[Mesh Node]]
  type              = RNodeInterface
  interface_enabled = yes
  port              = /dev/ttyACM0
  frequency         = 906625000
  bandwidth         = 62500
  txpower           = 14
  spreadingfactor   = 7
  codingrate        = 5
```

The radio values are not applied. The node echoes frequency, bandwidth, TX power and
spreading factor back so Reticulum accepts the interface, and uses the mesh's own PHY.
Reticulum aborts if the echo differs from what it sent, so there is nothing to tune
here; the node answers whatever is configured. The coding rate is not checked.

## 3. BLE: Sideband, the web client, other phone apps

With BLE enabled (`ble on`, PIN from `blepin`) and `kiss auto` set, the node advertises
as `RNode <node name>` (`RNode <first 4 hex of the node id>` if it has no name), which
RNode-capable apps look for. An app set to the exact old name must be changed after a rename. Pair it in
the phone's Bluetooth settings with the node's 6-digit PIN first, then pick the RNode
in the app (Sideband, or the Reticulum web client at
https://thatsfguy.github.io/reticulum-webclient/ over Web Bluetooth). For `rnsd` on a
host with Bluetooth, set `port = ble://RNode <node name>` in the `RNodeInterface` section.

A USB host and a BLE host are not served at once: a BLE host that has completed the
RNode handshake takes delivery. Attach one host to each node.

## 4. Fixed-peer TNC mode: `kiss <node-id>`

`kiss <node-id>` (persisted) is the older, simpler mode. KISS carries no destination,
so every data frame goes to the one configured peer, like a radio link; stock KISS
software can use it as a plain TNC. The node still answers the RNode handshake, so an
`RNodeInterface` works here too, but routing is point-to-point instead of by
destination. Inbound mesh deliveries arrive as KISS data frames with the source id
dropped. Prefer `kiss auto` for Reticulum.

## 5. Operational notes

- **Bluetooth.** Connect over USB, run `ble on` and read the 6-digit PIN (`blepin`, or
  the web page). Pair the phone or computer with that PIN before opening the app.
- **Several nodes.** The host needs a link to one node only. The mesh forwards to distant
  nodes by itself.
- **Security.** The mesh does not encrypt what it carries; Reticulum does. Bluetooth access
  to a node needs the PIN. The LoRa side is open by design.
