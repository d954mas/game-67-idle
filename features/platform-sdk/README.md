# Platform SDK

## Purpose

One C facade over the portal SDKs, so game code never calls `window.PokiSDK`,
`YaGames` or `bridge`. Two things stay apart:

- the **target** is where the build is published;
- the **SDK adapter** is what talks to that portal. `mock` is an adapter, not a
  target: `local` and `itch` use it because they have no portal SDK.

`publish-targets/targets.json` maps every target to its adapter and static policy.
CMake and the JavaScript tools read the same file. A build contains one adapter.

The module owns the facade, the adapters, ad and gameplay lifecycle rules, player
identity, the storage transport, portal leaderboards, web crash reports and the
target manifests. The game owns rewards, ad placements, save policy, monetization
balance and its portal account.

## Public surface

- `platform_sdk.h`: the facade.
- `platform_sdk_web.h`: installs the web backend, whole or in parts.
- `platform_lifecycle.h`: turns the input edge, the tick and the first presented
  frame into the portal's loading, ready and gameplay signals.
- `platform_hooks.h`: freezes the app clock and mutes the mixer while the tab is
  hidden or an ad plays, and owns the two ad points (`commercial_break`,
  `rewarded`).
- `platform_sdk_mock.h`: the hand-answered portal of a native local build;
  `platform_sdk_debug.h` draws it with `features/ui-kit`.
- `platform_sdk_cloud.h`: the storage transport under
  `features/game-state` cloud saves.
- `platform_sdk_measure.h`: portal analytics for one typed-event subscriber, never
  for gameplay code.
- DevAPI builds register `game.platform_sdk.state` and `platform.*`.

Documents:

- [contract.md](references/contract.md): semantics of the facade, events and
  adapters;
- [architecture.md](references/architecture.md): ad operations, storage, saves and
  crash reports;
- [publish-targets.md](references/publish-targets.md): target manifests, builds and
  release evidence;
- `references/portals/<portal>.md`: what each portal requires, with sources.

## Validation

```powershell
node --test features/platform-sdk/tests/platform_sdk.test.mjs
node features/platform-sdk/scripts/generate_release_bundles.mjs
node features/platform-sdk/scripts/scorecard.mjs --input features/platform-sdk/tests/fixtures/scorecard-sample.ndjson --pretty
```

Run `generate_release_bundles.mjs` after any change under `web/adapters/`,
`web/platform-sdk.js` or `web/runtime-diagnostics.js`. Otherwise the hashes in
`web/release/manifest.json` no longer describe what ships.

The local tests use portal doubles. A portal claim needs a run on that portal.

## Extension points

A new portal adds a target in `targets.json`, its manifest, an adapter in
`web/adapters/` and a packet in `references/portals/`.
