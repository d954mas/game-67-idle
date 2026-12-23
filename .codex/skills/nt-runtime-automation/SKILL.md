---
name: nt-runtime-automation
description: "Collect game runtime proof through DevAPI discovery, input, frame waits, GPU pass timings, OpenGL captures, screenshots, and recordings; maintain the shared automation helpers."
---

# NT Runtime Automation

Drive a running game and collect evidence with the helpers in
`ai_studio/runtime_automation/`; its `README.md` lists them all.

## Launch

A path worth repeating is a scenario, not a session: `node tools/game.mjs scenario`
(`ai_studio/runtime_automation/README.md`, "Scenarios"). Open a session to explore,
to measure, or for several windows at once.

Launch or reuse the game's native DevAPI build as its `README.md` says; use a web
build only when the question is about the web. The default port is `17890`, and the
game may override it. Send launch output to an ignored path such as `build/logs/`.

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/devapi_cli.py 17890 endpoints
```

`endpoints` and `command.describe` on the live game are the contract; do not keep a
separate list of commands. For scripts use `devapi_client.py`.

## Drive

Observe, act, `frame.wait`, observe.

- Send `frame.wait` as its own step, never batched with immediate commands.
- Select controls by their stable id from `ui.tree`; label text is a fallback, and a
  tree array index is never stable.
- Wrap `ui.click` and `input.*` in `DevApiClient.player_gated()`, so a live mouse does
  not push the synthetic input into another pointer slot.

## Capture

Take `capture.frame` or `capture.region` once the state is stable, then open the image.
`capture_window.py` is only for evidence about the operating-system window.

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/pixel_health.py tmp/captures/screenshot.png
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/ui_readability.py tmp/captures/screenshot.png
```

The first finds blank or flat frames, the second unreadable text. Many states at once:
`state_capture.py`.

Read before the work it covers:

- [GPU measurements](references/gpu-measurements.md): GPU pass times, GL call counts,
  upload sizes or bandwidth.
- [Game video capture](references/game-video-capture.md): recording with the game's
  own sound.

## Boundaries

- Shared helpers stay low level: device, input, frame, capture, state. A game owns its
  semantic commands and scenario scripts.
- Release builds expose no DevAPI commands unless the project changes that policy.
- After changing a shared helper run `node ai_studio/studio.mjs verify --domain runtime`.
