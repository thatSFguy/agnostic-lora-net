# T-Deck messenger (experimental)

A Reticulum messenger on the LilyGo T-Deck, with RLM as its radio: the T-Deck is a full node of the
mesh and relays for others, and the messenger is its app. Messages to and from a phone app work over the
air. It is what the web flasher and the releases have for the T-Deck. It has no Bluetooth and cannot serve
as an RNode for a phone or computer.

- `ui/`: the screens. They know a messaging network only as `Messenger.h` and the hardware only as
  `DeckHal.h`.
- `demo/`: the screens alone, with a made-up network.
- `net/`: the real one, LXMF over Reticulum, from `lib/lxmf`.
- `device/`: the T-Deck's screen, keyboard, trackball, touch panel and speaker, and `deck_app.cpp`,
  which ties it all to the node (`include/builtin_app.h`).

```
pio run -e lilygo-tdeck-esp32s3 -t upload       # on a T-Deck
pio run -e lilygo-tdeck-demo -t upload          # its screens with made-up people, no radio
bash test_deck/run.sh shots                     # on a PC: tests, and a picture of every screen
pio test -e native -f test_lxmf                 # the messages: test vectors, lost packets, restarts
bash test_lxmf/run.sh                           # the messages to and from stock Reticulum and LXMF
```

Tried on a T-Deck: the picture, touch, keyboard, trackball and sound work. Everything the trackball
does by rolling down can also be done by touch.

What the messages can and cannot do:

- What it sends: up to 253 bytes of text, in one packet. It opens no links, so it cannot send long
  messages or pictures.
- Reactions: "React" in a message's menu, six in the quick row (those used last come first) and 188 to
  choose from: what the phone app, the web client and the MeshCore app offer. One reaction per message is
  kept from each side. Messages saved before this existed cannot be reacted to.
- What it receives: single packets, and whatever others send over a link, up to 640 KB. Texts are shown
  up to 2,000 bytes, replies with the line they answer, reactions under the message they belong to.
- Pictures: baseline JPEG up to 5 megapixels, small in the chat and full screen when tapped. Sideband and
  Columba send WebP; for that, and for files and voice messages, only a note appears. The newest 24
  pictures are kept, 2 MB together. Over LoRa choose the smallest size the app offers: a picture of
  20 KB takes minutes, and nothing else gets through quickly meanwhile.
- Under every message that came in: signal of the last radio hop, hops through the mesh, and hops as
  Reticulum counts them. "Details" in a message's menu shows all that is known about it, and tapping the
  name above a chat the same about the person.
- A large message from someone whose announce was never heard waits a minute for it; then it is shown,
  marked "sender not verified".
- Five attempts, 15 seconds apart. "Delivered" means the other side signed for it.
- Current Reticulum ignores an address without proof of work. The T-Deck searches for its own at the
  first start, once, probably for a few minutes; until then nobody can see it.
- The key others encrypt to (the "ratchet") changes daily, and the T-Deck keeps the last twelve: who
  gets hold of it can read recorded messages of about the last twelve days, not older ones.
- Recipients that want more than 20 bits of proof of work per message are refused.

The screens come from the K.I.S.S. Messenger in
[meshcore-extras](https://github.com/thatSFguy/meshcore-extras), a fork of MeshCore (MIT, see
`LICENSE-MeshCore`). The emoji pictures are from Noto Emoji, Copyright Google Inc., Apache License 2.0.
