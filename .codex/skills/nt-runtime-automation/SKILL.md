---
name: nt-runtime-automation
description: "Collect game runtime proof through DevAPI discovery, input, frame waits, GPU pass timings, OpenGL captures, screenshots, and recordings; maintain the shared automation helpers."
---

# NT Runtime Automation

Collect runtime evidence or maintain helpers in `ai_studio/runtime_automation/`.

## Load Only What Applies

- `references/runtime-workflow-rules.md`: launch/reuse rhythm, evidence paths,
  native-first proof, and boundaries for game-specific smoke scripts.
- `references/devapi-pattern.md`: DevAPI discovery, command metadata, UI/input,
  frame sync, and capture flow.
- `references/visual-qa-checklist.md`: only when the task asks for visible
  runtime evidence; quality acceptance rules live in `ai_studio/quality/`.
- [Game video capture](references/game-video-capture.md): native audiovisual
  recording, decoded-media checks, and draft/master acceptance.

## Collect Evidence

Use the game's runbook for launch/reuse and the DevAPI port. Discover
`endpoints` and describe unfamiliar commands; live registration is the contract.
Choose shared helpers from `ai_studio/runtime_automation/README.md` as needed.

Use observe -> act -> `frame.wait` -> observe. Wrap interactive injection
(`ui.click`, `input.*`) in `DevApiClient.player_gated()` so a live mouse does not
put synthetic input in a non-primary slot. Capture after the state is stable.
Inspect screenshots and relevant runtime state before claiming the behavior.
Report evidence paths, failures, and coverage gaps.

## Native GPU measurements

Trace each reported metric from its DevAPI field to the engine timer or counter and its draw boundaries. Keep the scope, units and raw field name with the samples. A whole-frame GPU query cannot establish the absolute cost of a single pass. When a host returns the last resolved pass time, accept it only when its sample sequence advances. Treat unsupported, stale and missing results as unavailable.

Validate a new pass timer with a matching run that omits just the draws inside its scope. The segment should approach its empty cost while the frame still includes other work. Compare equal simulation steps, camera, resolution, census and poses on the verified adapter. Record binary and pack identity, warm-up and capture mode. Repeat timing comparisons in both orders and report the spread.

Use a separate frame capture to count actual GL calls and inspect their draw ranges, buffers and upload sizes. Check frame identity, trace coverage and overflow before summing. Label submitted upload bytes, calculated payload sizes and hardware memory traffic separately. Report DRAM bandwidth only when an appropriate hardware counter supplies the bytes and the measurement interval.

## Boundaries

- Runtime Automation owns local proof helpers, not engine DevAPI internals.
- Games own semantic commands and game-specific smoke scenarios.
- `ai_studio/quality/` owns acceptance rules such as player clarity or technical
  behavior evidence.
- `ai_studio/taskboard/` owns durable task state.
- Keep release builds automation-free unless the project explicitly changes that
  policy.

## Helper Maintenance

When changing shared helpers, follow their module contract and run targeted
tests while editing. At handoff, run the runtime owner check below; run the
architecture-map check when module ownership or registered paths change.
Collecting evidence with unchanged helpers does not require these owner checks.

```powershell
node ai_studio/studio.mjs verify --domain runtime
node ai_studio/architecture_map/validate_map.mjs
```
