# T-Deck messenger (in the making)

A Reticulum messenger on the LilyGo T-Deck, with RLM as its radio: the T-Deck is a full node of the
mesh, and the messenger is its app. Messages to and from a phone app work over the air.

- `ui/`: the screens. They know a messaging network only as `Messenger.h` and the hardware only as
  `DeckHal.h`.
- `demo/`: the screens alone, with a made-up network.
- `net/`: the real one, LXMF over Reticulum, from `lib/lxmf`.
- `device/`: the T-Deck's screen, keyboard, trackball, touch panel and speaker, and `deck_app.cpp`,
  which ties it all to the node (`include/builtin_app.h`).

```
pio run -e lilygo-tdeck-messenger -t upload     # on a T-Deck
pio run -e lilygo-tdeck-demo -t upload          # its screens with made-up people, no radio
bash test_deck/run.sh shots                     # on a PC: tests, and a picture of every screen
pio test -e native -f test_lxmf                 # the messages: test vectors, lost packets, restarts
bash test_lxmf/run.sh                           # the messages to and from stock Reticulum and LXMF
```

Tried on a T-Deck: the picture, touch, keyboard, trackball and sound work. Everything the trackball
does by rolling down can also be done by touch.

What the messages can and cannot do:

- Up to 253 bytes of text, in one packet. There are no Reticulum links, so long messages sent to the
  T-Deck do not arrive, and short ones only if the sender's app sends them **opportunistically** (in one
  packet) and not directly (over a link). Depending on the app, that has to be chosen.
- Five attempts, 15 seconds apart. "Delivered" means the other side signed for it.
- Current Reticulum ignores an address without proof of work. The T-Deck searches for its own at the
  first start, once, probably for a few minutes; until then nobody can see it.
- The key others encrypt to (the "ratchet") changes daily, and the T-Deck keeps the last twelve: who
  gets hold of it can read recorded messages of about the last twelve days, not older ones.
- Recipients that want more than 20 bits of proof of work per message are refused.

The screens come from the K.I.S.S. Messenger in
[meshcore-extras](https://github.com/thatSFguy/meshcore-extras), a fork of MeshCore (MIT, see
`LICENSE-MeshCore`). The emoji pictures are from Noto Emoji, Copyright Google Inc., Apache License 2.0.
