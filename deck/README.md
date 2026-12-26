# T-Deck messenger (in the making)

A Reticulum messenger on the LilyGo T-Deck, with RLM as its radio. The screens and the messages
exist, but not yet together on the device: there the screens still show made-up people and nothing
is sent.

- `ui/`: the screens. They know a messaging network only as `Messenger.h` and the hardware only as
  `DeckHal.h`.
- `demo/`: the made-up network.
- `net/`: the real one, LXMF over Reticulum, from `lib/lxmf`.
- `device/`: the T-Deck's screen, keyboard, trackball, touch panel and speaker.

```
pio run -e lilygo-tdeck-messenger -t upload     # on a T-Deck
bash test_deck/run.sh shots                     # on a PC: tests, and a picture of every screen
pio test -e native -f test_lxmf                 # the messages: test vectors, lost packets, restarts
bash test_lxmf/run.sh                           # the messages to and from stock Reticulum and LXMF
```

Tried on a T-Deck: the picture, touch, keyboard, trackball and sound work. Everything the trackball
does by rolling down can also be done by touch.

What the messages can and cannot do:

- Up to 253 bytes of text, in one packet. Longer ones need Reticulum links, which are not there yet,
  so long messages sent to the T-Deck do not arrive. Nor do short ones from a program that opens a
  link for them. Sideband and NomadNet use a single packet once they have heard the T-Deck's announce.
- Five attempts, 15 seconds apart. "Delivered" means the other side signed for it.
- Current Reticulum ignores an address without proof of work. The T-Deck searches for its own at the
  first start, once, probably for a few minutes; until then nobody can see it.
- The key others encrypt to (the "ratchet") changes daily, and the T-Deck keeps the last twelve: who
  gets hold of it can read recorded messages of about the last twelve days, not older ones.
- Recipients that want more than 20 bits of proof of work per message are refused.

The screens come from the K.I.S.S. Messenger in
[meshcore-extras](https://github.com/thatSFguy/meshcore-extras), a fork of MeshCore (MIT, see
`LICENSE-MeshCore`). The emoji pictures are from Noto Emoji, Copyright Google Inc., Apache License 2.0.
