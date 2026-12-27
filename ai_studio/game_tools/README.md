# Game Tools

The build, test, package and release CLI every game runs. A game keeps two thin
entrypoints:

- `tools/game.mjs` passes the game directory, and the game's own extra commands,
  to `game_cli.mjs`.
- `tools/build_web.mjs` passes the game directory to `build_web.mjs`, so the
  documented `node tools/build_web.mjs --preset ...` keeps working.

Both locate the Studio with `tools/lib/studio_root.mjs`, which stays in the game
because it is what finds this module. The CLI then builds and proves against the Studio it
was loaded from only: a `GAME_REPO_ROOT` that names another Studio is an error,
and both CMake trees get `-DGAME_REPO_ROOT` set to it.

## Contents

- `game_cli.mjs`: `doctor`, `native`, `build`, `run`, `test`, `playable`, `package`,
  `portal-check`, `verify`; test tiers come from CTest labels. `test` and
  `verify` run the Node suite beside the native build and CTest, keep test output in `build/logs/game-test.log` and print one summary
  line, with the tests over 5 seconds named, or the failing step's tail and the log path; `--verbose` streams it all.
  `native [--devapi] [--release]` builds the PC game for everyday work and prints
  the path of its executable; `build`, `run` and `playable` are web.
  PC debug trees, tests included, compile at `-O1` with asserts and symbols on;
  set `GAME_DEBUG_O0=1` for one at `-O0` when a debugger must see every variable.
  Before packaging, `verify` runs every test twice: in the debug tree, then in
  `build/native-release-tests`, for bugs only full optimization shows. `test --release`
  repeats the second run alone.
  `scenario <name>... | <file.py>... | --all` builds the PC DevAPI game and plays
  the scripts of its `devapi/scenarios/`, each in a fresh game with empty saves;
  pictures and video go to `build/scenarios/<name>/`, all pictures of a run to
  `build/scenarios/sheet.png` (`../runtime_automation/README.md`, "Scenarios").
  `clean` removes build variants and keeps `build/native-debug`; `clean --all`
  removes the whole `build/`.
- `build_web.mjs`: the web build plan and runtime build fingerprint.
- `package_web.mjs`, `package_web_smoke.mjs`, `minify_web_release.mjs`,
  `inject_asset_bytes.mjs`: the deterministic portal package and its proof.
- `lib/release_package.mjs` publishes the ZIP, manifest and exact WASM symbol
  map for both standard games and games with custom site validation. A game may
  declare client filenames, pack manifest location and symbol paths in
  `release/web-package.json`; omitted configuration uses `game.*` and
  `assets/game.ntpack`. A custom runtime still supplies its own site and
  loader validator to the CLI; ZIP construction, manifest and publication stay
  in Studio.
- `serve_web.mjs`: a loopback server for a built artifact. Run it from the game
  root, or through `node tools/game.mjs run`.
- `tunnel.mjs`: a public link for a phone or another device. `node tools/game.mjs tunnel`
  takes the game's web build, `--dir <folder>` any other page. It needs `cloudflared` and
  prints `TUNNEL_URL` only after the address answers; stopping it closes the link.
- `web_memory_census.mjs`: a page script installed before the game loads that
  keeps a ledger of live WebGL resources (estimated bytes by kind, programs) and
  the WebAssembly memory size and grows; needs no DevAPI. As a CLI it writes a GL
  inventory of a package; see "GL inventory" below.
- `web_memory_budget.mjs`: reads the `memory` object of a game's
  `content/web_budget.json` and checks a census against it; `verify` measures the
  packaged release at startup and, with `after_seconds`, once streamed content is in, on the budget viewport; it fails on overflow or an unsettled point. As a
  CLI it measures any site or package (`--site`/`--zip`, `--play 60`). Rule:
  `ai_studio/game_tools/web_memory_budget.md`.
- `web_budget.mjs`: the download budget, the `limits` object of the same
  `content/web_budget.json`; see "Download budget" below.
- `web_shot.mjs`: screenshots and frame times of a packaged ZIP from a plan of
  input steps, no DevAPI; see "Screenshots from a package" below. Its driver is
  `lib/web_page_plan.mjs`.
- `web_memory_soak.mjs`: a 30-60 minute memory soak; see "Memory soak" below.
- `steam_sdk.mjs`: finds the Steamworks SDK for a game's `native --steam`
  build (`--steam-sdk`, `NT_STEAMWORKS_SDK`, newest `steamworks_sdk_*/sdk` under
  `C:/develop` or `~/develop`) and returns the CMake flag and build-folder
  prefix; adoption is in `features/steam-platform/INSTALL.md`.
- `lib/runtime_build.mjs`: runtime source and build records. For a game without
  copied tooling the record includes a `tooling` input: the files here that
  change artifact bytes (`build_web`, `inject_asset_bytes`, `minify_web_release`).
- `lib/game_asset_packs.mjs`: validates game-owned deferred pack declarations,
  stages required packs and extends the package allowlist. Its source is also
  part of the runtime tooling fingerprint.
- `lib/copied_tooling.mjs`: the one test for a game that builds and packages the web
  with its own tools (`tools/package_web.mjs` present); see "Games with their own web
  tools" below.

ZIP writing comes from `ai_studio/core_harness/tool_lib/zip_store.mjs`.

`live_games.mjs` runs every live (non-frozen) game's `game.mjs test` against
this checkout after checking its dependency record (`version_drift`), and fails
if any game drifts or fails. Run it before merging an engine move or a shared
feature change.

## Builds are always current

- **Tools.** The engine pins clang, CMake, Ninja and Emscripten
  (`external/neotolis-engine/.toolchain-versions`). The CLI puts the pinned ones
  first on PATH (`lib/toolchain.mjs`) and starts a PC tree of other tools over.
  `cmake/build_tree.cmake`, included by every live game, stops configure on any other
  version, also when cmake is started by hand. After a pin moves, install with
  `python external/neotolis-engine/scripts/setup_toolchain.py` (Python 3.14).
  Linux images of room servers bring their own compiler and are not checked.
- **Engine libraries.** Each build tree has its own folder,
  `build/engine/<tree name>`: `build_tree.cmake` sets it. Never set
  `NT_PRESET_NAME` in a game; trees that share a folder link each other's libraries
  and Ninja does not notice.
- **Packs.** The pack builder writes a record of every file it read
  (`nt_builder_write_record`), and `game_pack_inputs` gives it to Ninja, so an edited
  engine shader or include repacks. A file `build_packs.c` opens with its own code
  is not in the record: list it in `DEPENDS`.
- **Code does not wait for packs.** `game_packs_before_link` builds packs beside the
  code; sources that include a generated pack header go in `HEADER_USERS`. After
  each PC build the CLI fails if a source uses a generated `.h` Ninja does not track
  for it (`lib/generated_headers.mjs`).
- **Cache.** ccache serves the engine and shared modules only; a game's own code
  changes too often to gain from it (`cmake/native_build.cmake`). A tree records
  the path of that hook, so after a checkout of a Studio commit without the file,
  delete the tree.
- **New trees.** `lib/native_configure.mjs` reuses CMake's answers about the compiler
  and system from an earlier tree with the same scripts, options and tools
  (`%LOCALAPPDATA%\game-build-cache\configure-seeds`; delete it to reset).
  `GAME_CONFIGURE_SEED=0` configures without it.

## Game-specific commands

A game adds commands in its shim; they are tried before the shared ones:

```js
process.exitCode = await main(process.argv.slice(2), {
  gameDir: GAME_DIR,
  commands: { dev: async (argv, { gameDir }) => "dev loop stopped" },
});
```

## Game hooks

The shim passes, beside `gameDir` and `commands`, only what the game owns:

- `doctor`: wraps `doctorGame`; `doctorGame({ ..., ciWorkflow: false })` for a
  game that keeps verification local and ships no CI workflow.
- `testTiers`: CTest tiers beyond `core|slow|taste` (PLW's `net`).
- `nativeTest`: usually `runNativeTests(gameDir, options, { settle })`, where
  `settle(runStep, env)` configures `build/native-debug` the game's way.
- `gameTarget`: a playable CMake target other than `game`; `native`, `scenario` and
  the tests build it.
- A game with its own web layout: `build`, `artifactDir`, `validateArtifact`,
  `package`, `smoke` and `portalArtifact: { args, replacesFeatureInspect? }`.
  portal-check runs the feature's `artifact_tools inspect` and then the game's
  check; the inspect is dropped only with a stated reason, printed on every run.
- `build_web.mjs` takes `configureArgs: (args) => ({ host, web })`, extra `-D`
  options for the asset host tree and the web tree of one build.

A build may record `remote_endpoints.json` (`{ "allowedRemoteUrls": [...] }`)
beside its `bin/`: the packaged smoke then admits only those endpoints, failed
as if the player were offline. A `game.js.symbols` map the link leaves in `bin/`
moves one level up with a digest of its linked WASM. The shared release build
asks Emscripten to emit the map; packaging requires it, checks the digest and
keeps the map beside the ZIP, including with `--no-build`. A
`version` in `game.json` names the artifact `<id>-<target>-v<version>-<hash>`.
`THIRD_PARTY_NOTICES.txt` may ride in any web root. `wasm-devapi-perf` is the
optimised DevAPI build for performance measurements.

## Portal builds with and without assert text

Use `node tools/game.mjs package --target <portal> --assert-text` for a portal playtest, then `node tools/game.mjs package --target <portal>` for the final release. The assert-text release uses `wasm-release-asserts`: Release optimization and minification, `NT_ASSERT_MODE=2`, and a shared platform-sdk assert reporter that writes the failed expression, file, and line into the engine crash log before trapping. The final release uses `wasm-release` with `NT_ASSERT_MODE=1` and no assert text. An assert-text archive has `-asserts-` in its filename; both its ZIP metadata and compiled WASM witness identify the preset. Separate build directories and runtime fingerprints keep the two variants apart. `--assert-text` also works with `build`, `run`, `playable`, `portal-check`, and `verify`. Only the human lead starts Poki playtests.

A game's `cmake/GameOptions.cmake` must allow `wasm-release-asserts` as a runtime profile. The shared `platform_sdk_crash()` CMake helper installs the assert reporter automatically in FULL web builds; games that do not use that helper still get FULL assertions on stderr but do not get the assertion text in the crash report. Capture starts after the game calls `nt_crash_init`.

## Deferred game packs

A game may declare required shipping packs in `assets/runtime-packs.json`:

```json
{
  "schema": "ai_studio.game.asset_packs.v1",
  "packs": ["assets/forest.ntpack", "assets/ruins.ntpack"]
}
```

The native `game_asset_packs` target must produce each file in `bin/assets/`.
The web builder copies every declared pack and fails when one is missing or
empty. Declarations allow at most 64 unique, flat, lower-case pack names;
`assets/game.ntpack`, traversal, wildcards and symbolic links are forbidden.
The game owns when to fetch and mount these packs; declaring them does not
preload them. Portal manifests stay game-independent.

The builder keeps `game-asset-packs.json` beside web `bin/`, outside the shipped
artifact. This bounded record lets rebuilds remove only formerly declared packs
that are no longer needed. Target-optional packs such as music retain their
existing behavior. Games without a declaration retain the existing file set.

Packaging requires every declared pack, records the declaration in
`release.json.assetPacks`, and rechecks the same exact allowlist and nonempty
payloads after reopening the ZIP. Nonempty declarations are also recorded as
`runtime-build.json.assetPacks`, inside the canonical fingerprint carried by the
compiled WASM witness. Packaging compares this witnessed list with the source
declaration; reopening compares it with `release.json.assetPacks`, so removing a
pack and rewriting ordinary ZIP/sidecar hashes cannot erase the requirement.
The declaration copy and pack bytes also participate in the release metadata
and artifact hashes. The source declaration and staging
record are not shipped as separate files.

### Required asset readiness

The blank template's web verification holds the required pack, checks Reload after ten failed requests, then serves the pack on the tenth attempt after reload. Games using `startup-pack` and declaring `webReadinessAsset` get the same boundary checks plus their SDK readiness check.

Games with an asynchronous startup pack can set `"webReadinessAsset": "assets/game.ntpack"` in `game.json`. During `node tools/game.mjs verify`, Chrome holds that file on the reopened archive, returns HTTP 503 until the game offers a reload, then lets the retry succeed. The loading overlay must stay visible while the request is held. The SDK must receive `gameLoadingFinished` and `gameReady` only after recovery. This check uses the standard web shell's `game-loading-overlay`, `runtime-overlay`, and `runtime-reload` elements.

## Release optimization gate

Release code is compiled and linked for speed. `-Os`, `-Oz` and a
`MinSizeRel` build type are forbidden, and so is a release compile or link below
`-O2`. A size budget is met by removing code or data, never by these flags.
There is no per-target exception.

`release_opt_flags.mjs` enforces it in two layers:

- Source scan: CMake files (and `CMakePresets.json`) anywhere in the game and in
  `templates/`, `features/`, `ai_studio/game_tools/`, plus build-tool code in a
  game's `tools/`. Comments are ignored; untracked files count. It runs in every
  `build`, `test`, `playable`, `package` and `verify`, and before every
  game-owned command, before anything else.
- Effective flags: `ninja -t compdb -x` on the release tree beside the
  artifact (`dirname(artifactDir)`), response files expanded. Any `-Os`/`-Oz`
  token in any command fails (environment, launcher, a `wasm-opt` step), and so
  does a compile or link whose last `-O` is not `-O2`, `-O3` or `-Ofast`. This
  catches flags from any source: game, feature, template, engine or toolchain.
  It runs after `build` and `playable`, and after `package` and `verify` build
  the archive; a failing package's ZIP is deleted.

A game's shim cannot replace the gate: `executeGameCommand` takes its test seams
in a third argument that `main` never passes. The Studio runs the source scan in
`features.contracts` and `reference-template`, and the effective check through
the reference template's `verify` in `reference-template.web`.

```powershell
node ai_studio/game_tools/release_opt_flags.mjs                    # Studio sources
node ai_studio/game_tools/release_opt_flags.mjs --game <game-dir>  # a game's sources
node ai_studio/game_tools/release_opt_flags.mjs --build <tree>     # a configured release tree
```

## Release ZIPs and pack inputs

itch.io packages use lossless Deflate, other targets STORE. Verification also opens
STORE itch.io archives. itch.io does not compress `.ntpack` on the way to the player, so
its package holds every pack as gzip under the same name; itch.io recognises that and
serves it with `content-encoding: gzip`.

Games whose pack builders resolve binary paths from manifests can use
`ai_studio.game_release_assets.v2` in `assets/release_inputs.json`. The native
build writes `bin/pack-inputs.txt` after completing its packs. The web build
binds those paths, hashes of the input files and staged packs, and the runtime
fingerprint in `pack-input-receipt.json` beside `bin/`. The packager checks the
receipt against the release input and provenance lists. This runner keeps the
receipt outside the upload ZIP.

## Games with their own web tools

A game with `tools/package_web.mjs` builds, packages and serves its web version with
its own files in `tools/`; the CLI, tests and PC build still come from here.
`preview_game.mjs` then loads the game's own `tools/build_web.mjs`. To port such a
game, replace those files with the shared ones and keep only what is really its own,
as the hooks above.

## Tests

```powershell
node --test --test-concurrency=4 ai_studio/game_tools/tests/*.test.mjs
```

They run in the Studio `template-release` domain, not in each game's `test`.

## Download budget

`node ai_studio/game_tools/web_budget.mjs --site <dir> --budget <web_budget.json> [--first <path in site>]... [--enforce] [--assert-text]`

Measures a staged site and writes `size-report.json` beside it. The first download
is the page and runtime at the site's root plus every `--first` file, the files
play waits for. Which files those are is the game's knowledge, so a game wraps the
tool: it reads its pack manifests and passes each boot pack with `--first`, and its
web build runs the wrapper. `--enforce` fails on a limit passed; release builds use it.

A `limits` entry names any `measured` field of the report: `first_download_raw`,
`_gzip`, `_brotli`, `_zstd`, `_served` (the least compressing host: gzip for page and
runtime, packs raw), `all_raw`, `all_gzip`, `wasm_raw`, `wasm_gzip`. The file's
`memory` object belongs to `web_memory_budget.mjs`; an optional `profile` is copied to
the report.

## Screenshots from a package

`node ai_studio/game_tools/web_shot.mjs --zip <package.zip> --out <dir> [--mode desktop|phone|phone-land] [--lang <code>] [--save <file> --save-key <slot>] [--storage '{"key":"value"}'] [--plan '<json>'|<file>] [--tag name]`

Works on a release ZIP with no DevAPI: it serves the unpacked site, waits for the
load, taps the canvas centre once, then runs the plan. `--save` writes a file's text
to the storage slot `--save-key` once per tab; `--storage` writes full keys on every
load. A game's wrapper supplies its slot and picks its newest ZIP. Plan steps:

```json
[["wait", 500], ["shot", "name"], ["burst", "name", 3, 100], ["hold", "w", 800], ["key", "e", 80],
 ["walkburst", "w", "name", 3, 100], ["keys", ["w", "d"], 800], ["click", 195, 400], ["move", 195, 400],
 ["perf", 3000, "name"], ["blur"]]
```

Keys are lower-case letters, `" "` and `"Escape"`. `perf` prints the mean and p95
frame gap. A wrong step or key is refused before Chrome starts.

## GL inventory

`node ai_studio/game_tools/web_memory_census.mjs --zip <package.zip> --out <report.json> [--places <file.json>] [--symbols <file.js.symbols>] [--shaders <dir,dir>] [--mode phone|phone-land|desktop] [--lang <code>] [--save <file> --save-key <slot>] [--storage '{"key":"value"}']`

Answers what a build really uses: every texture, buffer, renderbuffer, framebuffer
and program with the wasm call stack that made it (`owner`, through `--symbols`),
what each program's samplers read, how far each stream buffer was written, and
median per-frame GL calls at named places. `--shaders` names programs by matching
their compiled source against the shader files in those folders.

Places are the game's scenario, plan steps from the section above:

```json
[{ "name": "spawn", "plan": [["wait", 14000]] },
 { "name": "shop", "plan": [["hold", "d", 1400]] },
 { "name": "roam", "reload": false, "plan": [["hold", "w", 5000]] }]
```

Each place loads the page anew unless `"reload": false`; the report's resources are
those of the last place. Without `--places` the page is measured once after load.
The wrapper on every GL call costs frame time, so it stays out of the plain
`MEMORY_CENSUS_HOOK` that `verify` measures budgets with; read frame times from `web_shot.mjs`.

## Memory soak

`node ai_studio/game_tools/web_memory_soak.mjs --site <dir>|--url <url> [--driver <module.mjs>] [--minutes 30] [--warmup 10] [--sample 10] [--seed 1] [--viewport 390x844@2] [--out <dir>]`

The soak opens the page in headless Chrome with the census installed, runs a
seeded driver, samples every `--sample` seconds and judges the post-warm-up
peaks: the last third may not exceed the first by more than each series'
tolerance (WASM heap 1 MiB, heap grows 0, GPU ledger 2 MiB, GL objects 64,
programs 2; the JS heap is reported, not judged). Output: `soak.json` and
`soak.md`; the exit code is non-zero on growth or a page exception.

Without `--driver` the UI monkey taps, drags and presses keys anywhere. A game
plugs in its own transitions with a driver module in the game:

```js
export function createSoakDriver(options) {
  return {
    openPage: async ({ url, viewport }) => page,   // optional; default openCensusPage
    ready: async (page) => {},                     // optional; default: a GL context and the WASM memory exist
    tick: ["name", async (ctx) => {}],             // optional; runs before every action
    actions: [["name", async ({ page, rand, pick, sleep }) => {}]],
    sample: async (page) => ({ my_bytes: 0 }),     // optional extra series
    tolerance: { my_bytes: 1048576 },              // judges the extra series
    fatal: /DevAPI unavailable/,                   // optional; an action error that ends the soak
    pauseMs: [2000, 8000],
    columns: ["wasm_bytes", "my_bytes", "gpu_bytes"],
  };
}
```

A page from `openCensusPage` has `call(method, params)` (CDP), `evaluate`,
`census()`, `errors` and `viewport`; a DevAPI game wraps it with its own calls.
From code, `runMemorySoak({ site, driver, minutes, warmup, sample, seed, out })`
returns the report, so a game's `slow`-tier test asserts `report.verdict.pass`.
