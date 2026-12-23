---
name: nt-runtime-automation
description: "Drive a running game through its DevAPI: explore commands and state, send input, take screenshots, record video with sound, measure GPU passes. Also for changing the shared automation helpers."
---

# NT Runtime Automation

Control a running game and collect evidence with the helpers in
`ai_studio/runtime_automation/`; its `README.md` describes them.

## Scenario or session

A path worth repeating is a scenario: `node tools/game.mjs scenario`
(`ai_studio/runtime_automation/README.md`, "Scenarios"). It launches the game, keeps
the player's saves safe, checks each picture for a blank frame and records video.
Look in the game's `devapi/scenarios/` first.

Open a session by hand to explore, to measure, or for several windows at once.

## Session

Launch or reuse the game's native DevAPI build as its `README.md` says; use a web
build only when the question is about the web. The default port is `17890`, and the
game may override it. Send launch output to an ignored path such as `build/logs/`.

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/devapi_cli.py 17890 endpoints
```

`endpoints` and `command.describe` on the live game are the contract; do not keep a
separate list of commands. A script uses `devapi_client.py`: `running_game(...,
empty_saves=True)` launches a game that cannot touch the player's saves.

Observe, act, `frame.wait`, observe.

- Send `frame.wait` as its own step, never batched with immediate commands.
- Select controls by their stable id from `ui.tree`; label text is a fallback, and a
  tree array index is never stable.
- Wrap `ui.click` and `input.*` in `DevApiClient.player_gated()`, so a live mouse does
  not push the synthetic input into another pointer slot.
- Take `capture.frame` or `capture.region` once the state is stable, then open the image.

Read before the work it covers:

- [Video](references/game-video-capture.md): recording the game with its own sound.
- [GPU measurements](references/gpu-measurements.md): GPU pass times, GL call counts,
  upload sizes or bandwidth.

## Boundaries

- Shared helpers stay low level: device, input, frame, capture, state. A game owns its
  semantic commands and scenario scripts.
- Release builds expose no DevAPI commands unless the project changes that policy.
- After changing a shared helper run `node ai_studio/studio.mjs verify --domain runtime`.
