# T-Deck messenger (in the making)

A Reticulum messenger on the LilyGo T-Deck, with ALN as its radio. So far it is the screens, with
made-up people: nothing is sent.

- `ui/`: the screens. They know a messaging network only as `Messenger.h` and the hardware only as
  `DeckHal.h`.
- `demo/`: the made-up network.
- `device/`: the T-Deck's screen, keyboard, trackball, touch panel and speaker.

```
pio run -e lilygo-tdeck-messenger -t upload     # on a T-Deck
bash test_deck/run.sh shots                     # on a PC: tests, and a picture of every screen
```

The screens come from the K.I.S.S. Messenger in
[meshcore-extras](https://github.com/thatSFguy/meshcore-extras), a fork of MeshCore (MIT, see
`LICENSE-MeshCore`). The emoji pictures are from Noto Emoji, Copyright Google Inc., Apache License 2.0.
