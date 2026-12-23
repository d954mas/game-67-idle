# Game video

The running game records itself: `game.record.start` and `game.record.stop` from
`features/game-recording` write an MP4 of the engine's frames with the game's real
sound mix. The game must have that module; if the commands are missing, install it
(`features/game-recording/INSTALL.md`). It works in Windows native DevAPI builds only.
Raw engine `record.*` commands attach no sound; do not use them instead.

## Record

- In a scenario: `with game.video("name"):` around the action. It unlocks the sound,
  switches to real time and checks the recorder's receipt.
- A game with `capture/catalog.json` also has authored shots: `capture shot <id>`, and
  `capture live` for free play. Read the catalog before choosing an id.
- In a script of your own: unlock the sound with an ordinary key press, start, act on
  the wall clock, stop.

The recording is real time: do not call it deterministic or frame-exact. In Codex, run
it with `sandbox_permissions: "require_escalated"` when the sandbox cannot reach the
game's window or audio device.

## Check

Each take is a draft. Look at frames from different moments and check that the sound is
not silent. `valid` in the receipt proves the encoder, not the picture, and an FPS value
does not prove smooth motion. `capture` decodes the whole file by itself; elsewhere use
`validate_native_media` from `native_record_media.py`. To prove sync, find one event
that is both seen and heard.

After changing the recording code, try mute, pause, restart and shutdown.
