# Game video

The running game records itself: `game.record.start` and `game.record.stop` from
`features/game-recording` write an MP4 of the engine's frames with the game's real
sound mix. The game must have that module; if the commands are missing, install it
(`features/game-recording/INSTALL.md`). It works in Windows native DevAPI builds only.
Raw engine `record.*` commands attach no sound; do not use them instead.

## Record

- In a scenario: `with game.video("name"):` around the action. It unlocks the sound,
  switches to real time and checks the file.
- In a script of your own: `record` from `ai_studio/runtime_automation/game_video.py`
  (its README, "Video").

The recording is real time: do not call it deterministic or frame-exact. In Codex, run
it with `sandbox_permissions: "require_escalated"` when the sandbox cannot reach the
game's window or audio device.

## Check

Both ways decode the whole file and fail on a broken one. They do not judge the picture:
look at frames from different moments. To prove sync, find one event that is both seen
and heard.

After changing the recording code, try mute, pause, restart and shutdown.
