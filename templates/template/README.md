# Blank Game Foundation

A runnable game with an intentionally empty screen: a native and a web build, state
and saves, optional DevAPI and an explicit lifecycle, without entities, UI, content,
audio, economy or portal behavior.

## Start here

- `node tools/game.mjs native` builds the PC game; `--devapi` builds the one
  automation drives.
- `node tools/game.mjs scenario <name>` plays a script from `devapi/scenarios/` in a
  fresh game with empty saves. Create that folder with the first script.
- `node tools/game.mjs test --only <ctest-name>` runs one native test;
  `node tools/game.mjs test` runs all core tests and the tooling checks.

`src/main.c` sequences the shell: startup, one frame, shutdown. The frame is four
phases in a fixed order, `platform begin -> tick -> present -> platform end`, each in
its own `src/shell/shell_<phase>.c`; `src/shell/shell.h` states the contract. Game
logic belongs in feature modules, called by `src/features/game_features.c`. The
supplied renderer only clears the frame.

The template uses `features/game-state` and the `platform-sdk` web bootstrap. Add
other modules only when the game uses them.

Recording needs an audio device, so the starter keeps
`NT_DEVAPI_GROUP_RECORDER=OFF`. Once the game has audio-core, follow
[game-recording installation](../../features/game-recording/INSTALL.md).

## Lifecycle

`World` holds runtime state. Persistent state is declared in
`state/game_state.schema.json`, registered in `src/shell/shell_boot.c` and loaded in
`src/shell/shell_tick.c`. The order of the feature phases and the other code rules:
[CONVENTIONS.md](CONVENTIONS.md).

## Safe area

The web shell gives UI Kit the safe-area insets through
`window.__gameSafeAreaInsets()`. A phone reserves at least 32 CSS pixels at the top in
portrait and at both sides in landscape; a larger browser inset wins. Draw the world on
the whole canvas and use the insets for UI and hit regions.

## Web and release tooling

Run `node tools/build_web.mjs --preset wasm-release`, then
`node tools/game.mjs verify --target itch --template-proof`. The CLI belongs to
the Studio (`ai_studio/game_tools`); the game's `tools/` files only call it.

The template proof requires an empty frame and two WebGL context-loss/recovery
cycles. Normal game verification requires rendered content. The foundation has
no persistent GPU resources; after recovery it acknowledges the first presented
frame so the web bootstrap can clear its recovery overlay.

## Required web pack

The web starter loads `assets/game.ntpack` through `startup-pack` before running the first gameplay tick. If ten network attempts fail, the loading screen offers Reload. The first playable frame releases background downloads.

## Optional music delivery

Place licensed, game-owned MP3 tracks under `assets/audio/music/`. The native
pack builder discovers them recursively, writes `assets/music.ntpack` beside
`game.ntpack`, and generates typed IDs in the build's `generated/game/music.h`.
For example, `assets/audio/music/town.mp3` becomes `audio/music/town` and
`ASSET_BLOB_AUDIO_MUSIC_TOWN`. Short cues belong in the core game pack.

List every source that includes `game.h` or `music.h` in `HEADER_USERS` of
`game_packs_before_link` (`CMakeLists.txt`). It recompiles when the packs change; the build
fails and names a source you forgot.

`game_music_pack` starts the optional request on an update after the first
complete frame has been swapped to the screen. Never add music readiness to
the startup barrier: a slow or broken music pack must not stop the game. Once
the game has audio settings, pass "music is on and audible" to
`game_music_pack_update(wanted)` instead of the starter's `true`, so muted music
is not downloaded. After a final failure, switching `wanted` off and on tries
again. Shut audio down before the shell unmounts the pack.

This is delivery infrastructure, not a music player. Install `audio-core`
following `features/audio-core/INSTALL.md`, request track BLOBs only after
`game_music_pack_state() == NT_PACK_STATE_READY`, and decode long MP3 tracks
with `audio_clip_stream`. Playback also needs a real browser gesture and the
game's pause policy. A working example: `ai_studio/feature_testing/consumer`.

Without tracks there is no music pack.

Focused checks from this folder:

```text
node tools/game.mjs test --template-proof --only test_game_music_pack --only music_packaging
```
