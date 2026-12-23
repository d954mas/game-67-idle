# game-events

## Purpose

The per-frame event log, its rendering, the DevAPI tail and local analytics. Higher
modules emit events here; analytics and DevAPI tools read them. The module does not know
portals, items, saves or game content.

## Public surface

The headers and capabilities listed by `feature.json.provides` are public;
template composition and private implementation files are not.
There is no capacity probe: in a healthy frame the arena and the log always
have room, so domain code emits without asking. A frame that runs out is a
developer error -- a runaway cascade or a game that genuinely needs bigger
caps -- and it asserts in development, telling you which one to raise. Release
drops the event and counts it, because the log is telemetry and the state is
the truth; refusing a mutation to protect a telemetry line would trade the
player's action for a diagnostic.

`game_event_render` needs a buffer of `GAME_EVENT_RENDER_LINE_MAX`. A render that does not
fit asserts.

## What It Owns

- Fixed per-frame event log and payload arena.
- Descriptor contract for generated or hand-written typed event payloads,
  including repeated sections (N fixed-size records packed inline after the
  payload struct, walked through `game_event_record_t`).
- Generic descriptor-driven JSON rendering.
- Optional `nt_log` mirror for ordinary local/debug builds (`[ev] ...`).
- DevAPI tail recorder and `game.events.tail` command in DevAPI builds.
- Local NDJSON analytics writer in analytics-enabled builds.

## What It Does Not Own

- Game-specific events or closed payload vocabularies.
- Portal SDK logic or publish-target policy.
- Analytics decisions such as scorecard thresholds or portal forwarding.
- Save/load persistence semantics.

## Event Model

Events are transient frame data, not state. Producers emit payload copies into a
fixed arena; consumers read them in the same frame during react/record phases.
State remains the source of truth.

## Contexts

The global API is the default context: one log, cleared by
`game_event_frame_reset`, driven through the emit/react/record phases. A caller
that needs a log of its own -- a simulated room, one per process slot -- gives a
`game_events_ctx_t` its own memory (`game_events_ctx_memory_bytes`, aligned to
`max_align_t`) and caps. A context never allocates and shares nothing with
another context or with the default one: its seq, tick, drop counter and
warnings are its own.

A context is double-buffered and has no phases. `game_events_ctx_emit` appends
to `cur`; `game_events_ctx_swap` turns `cur` into `prev` and hands back the old
`prev`, poisoned (`0xDD` in debug) and empty, as the new `cur`. So a tick's
events are readable through `game_events_ctx_prev` for exactly one tick after
the swap that ended it, which is what a system late in the order needs to react
to an event emitted by an earlier tick. Overflow follows the default context's
contract against the context's own caps.

Typed event producers register descriptors from their owning feature or game
layer. `game-events` renders any descriptor-compatible event generically, so
DevAPI and analytics do not need per-feature code.

`game_analytics` writes the same descriptor-rendered event shape and appends
`time_ms` at record time for local NDJSON/scorecard use. The in-frame event log,
DevAPI tail, and ordinary `[ev]` log mirror remain frame-scoped and do not carry
wall-clock timestamps.

## Validation

```powershell
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "test_game_event|test_game_analytics" --output-on-failure
```

## Extension points

Add descriptors, optional sinks, and guarded adapters through documented
registration seams; game-specific event policy stays game-owned.
