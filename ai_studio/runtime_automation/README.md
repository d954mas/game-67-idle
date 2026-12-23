# Runtime Automation

AI Studio module for local runtime preview and proof automation.

## Role

Runtime Automation owns game/runtime interaction helpers used by agents during
native playable work:

- DevAPI TCP client and minimal CLI.
- Native debug launch/reuse helpers.
- Catalog-selected non-proof web preview through game-owned build plans.
- Engine framebuffer screenshots, explicit window screenshots, and native game
  audiovisual recording through DevAPI.
- PNG encode/decode utilities used by capture and health checks.
- Pixel-health checks for blank or flat screenshots.
- Responsive viewport capture and portal reserved-zone check for any game.
- Scenarios, and the comparison of each picture with the game's window list.

This module does not own engine DevAPI implementation, game-specific commands,
game state schemas, or task state. The engine owns DevAPI runtime behavior;
games own the commands they expose; `ai_studio/taskboard/` owns durable work state.

Launch helpers wait eight seconds for DevAPI; `running_game(startup_timeout=30.0)` or
`--startup-timeout` allows a slower start. The timeout of each request is separate.

## Commands

```powershell
node ai_studio/dev_environment/python_run.mjs -m unittest discover -s ai_studio/runtime_automation -p "*_test.py"
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/devapi_cli.py 17890 endpoints
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/iterate.py --json
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/iterate.py 17890 --reuse --json
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/pixel_health.py tmp/captures/screenshot.png
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/capture_window.py --process-id <pid> --output tmp/captures/window.png
node ai_studio/runtime_automation/web_local_mock_probe.mjs --url http://127.0.0.1:8092/ --cdp http://127.0.0.1:9222 --out games/<game-id>/.ai_studio/evidence/local-mock/<observation>.json
```

DevAPI screenshots use the engine's `capture.frame` and `capture.region`
commands. Capture errors propagate to the caller. Use `capture_window.py`
explicitly when the required evidence includes the operating-system window.

## Scenarios

A scenario is one Python file in the game's `devapi/scenarios/` that reaches a
screen or a game moment and captures it:

```python
"""Settings opened from the title."""

def run(game):
    game.click("title/settings")
    game.shot("settings")
```

`node tools/game.mjs scenario <name>` plays it (`scenario.py`). The runner owns the
launch, empty saves, time, output folders and shutdown; the file holds only the
steps. A name that starts with `_` is a helper module, not a scenario, and
`ARGS = [...]` in a file passes flags to the game.

| Step | Does |
| --- | --- |
| `game.do("save.load id=x")` or `game.do("save.load", id="x")` | any DevAPI command; returns its result |
| `game.click(id)`, `game.wait_for(id)` | wait until the UI element is there, then click it or return it |
| `game.wait(seconds)`, `game.frames(n)` | play on in game time |
| `game.shot(name)` | one picture; fails on a flat frame |
| `with game.video(name):` | an MP4 with the game's sound; needs `features/game-recording` |
| `game.elements()` | names on the screen, to find an id |

- Time moves only when the scenario asks, in fixed steps, so a slow PC gives the
  same run. A long wait passes undrawn and costs almost nothing. Inside `video`
  the game runs in real time and is not frame-exact.
- Start close to the goal: a save or a state command beats clicking through menus.
- Prove each arrival with `wait_for` or an `assert`; a click that did nothing
  otherwise ends in a good picture of the wrong screen.
- Loops with random content repeat only if the game seeds them.
- `--size 1280x720,1920x1080` plays the scenario once at each window size; the sheet
  then shows one screen per row. A game that ignores `--window-size` fails the run.
- Two copies of the game, a browser, or a performance measurement stay scripts of their
  own over `devapi_client.py`; the authored video catalog is described below.

### The window list

`design/ui_window_contracts.json` names every window of the game and what it is
allowed to do. It holds intent only: how a window looks stays in the code, how to
open it stays in a scenario.

```json
{
  "schema": "ai_studio.ui_window_contracts.v2",
  "windows": [
    {"id": "shop/window", "about": "Buying upgrades"},
    {"id": "maps/window", "about": "Map library", "scroll": "The list grows with every map"}
  ]
}
```

`scroll` and `adaptive` (another arrangement in a tall window) are exceptions; the
value is the reason. Without them a window neither scrolls nor rearranges. A scroll
is allowed by the lead alone: never add the key to silence a note, make the content
fit or ask.

Each `game.shot` compares the screen with the list and the run ends with advice, not
a failure: a window that is not in the list, a modal without a name, content that
scrolls without permission, and after `--all` the listed windows no scenario showed.
A window is recognised by an element id that ends in `/window` or stands in the list.
`adaptive` is not checked. A window that is neither a modal nor named goes unnoticed. A game
without the file gets one line saying so.

## Fast web preview

Use web preview for browser-specific work; ordinary gameplay iteration should
use the game's documented native path. Run web preview from the Studio root
with a canonical catalog game ID:

```powershell
node ai_studio/runtime_automation/preview_game.mjs --game <game-id> --preset wasm-devapi-debug
```

Use `wasm-debug` when DevAPI is unnecessary. The adapter uses the game's exported
build-plan API, preserving its own build steps and artifact layout. Catalog and
physical-path checks run before importing the game builder. Unsupported builder
APIs fail explicitly. Plans were checked across eleven catalog games and three
local derivative checkouts; the CLI selects canonical catalog mounts.

Preview skips the full source-tree fingerprints before and after compilation.
It clears the compiled fingerprint, removes an older proof record before the
build and writes `ai_studio.runtime_build.preview.v1` with `proof: "none"`.
Only debug presets accept this mode. Release packaging rejects this record;
native capture and formal release checks retain their source freshness checks.
The next ordinary build restores proof generation in the same build directory.

Keep the game's local server running and refresh after incremental builds.
Run only tests for the changed contract while editing. Use ordinary builds and
the owning module's checks at integration, capture or release boundaries; the
complete Studio gate belongs at CI/acceptance boundaries. Preview build time
still includes actual CMake/compiler work and varies with changed inputs.

The current starter and shared feature consumer also accept
`node tools/build_web.mjs --preset wasm-debug --preview` from their own roots.

## Gameplay recording

Run one command from a game root:

```powershell
.\capture.cmd live
.\capture.cmd shot intro
```

`live` opens a normal controllable game and writes one MP4. `shot` launches a
fresh unsaved game, then applies the catalog setup and event schedule. REC
playback is realtime at 1×. Both print the final `tmp/captures/<take-id>/edit.mp4`
path. The recorder is the running game's `game.record.start`/`game.record.stop`
DevAPI pair; stop returns video/audio cadence and A/V drift evidence in
`capture.json`. The catalog owns the initial fixture and event schedule;
realtime execution and the MP4 are not frame-exact or byte-identical between takes. There is no
montage, retiming, x4 mode, or preroll in the result.

Relative `--out` paths belong to the selected game, independent of the Studio
runner's working directory. A take directory containing `edit.mp4` or
`capture.json` is refused; choose a new directory so a failed retry cannot
pair an old success receipt with newly overwritten video.

Before recording, the helper sends a player-gated ordinary `input.key` event
and waits three game frames so runtime audio can unlock. The default gesture is
`W` held for two frames; a catalog default or shot may supply an `audio_unlock`
action with `method` and `params`. Unlock runs before the shot fixture, and
player input stays gated through the whole scenario. Authored shots
remain realtime: setup or warmup `time.step` actions become host-wallclock waits,
and an explicit `time.set_mode` to `manual` fails with a migration diagnostic.

### What a recording proves

`capture` first rebuilds the game's native target (`build/devapi-debug`, target `game`)
and refuses a missing or foreign CMake cache, so an old executable is never recorded. A
game with another client target names it in the catalog's `executable` as
`build/<dir>/bin/<target>`; `--executable` follows the same rule. The path must stay in
the game's `build/` and pass through no link.

The receipt `nativeBuild` in `capture.json` holds the source fingerprint and the
executable's hash. Sources, executable and cache are compared again after the
recording; an edit during it invalidates the take, so record again once the edit
settles. Full build logs are in the take's `.preflight/`. The receipt says nothing about
a web build, a portal package or a release.

Each game owns `capture/catalog.json`:

```json
{
  "version": 1,
  "executable": "build/devapi-debug/bin/game.exe",
  "defaults": {"size": "1920x1080", "fps": 30, "ticks_per_frame": 2},
  "live": {"seconds": 15},
  "shots": {
    "intro": {
      "seconds": 3,
      "warmup_ticks": 2,
      "setup": [{"method": "game.scene.stage_intro"}],
      "events": [{"frame": 30, "method": "input.key", "params": {"key": "W"}}]
    }
  }
}
```

`fps` is the MP4 frame rate; `ticks_per_frame` selects the simulation rate
in Hz: `fps * ticks_per_frame` before REC. It is not an exact tick count for
each encoded frame. During REC the game runs normally;
`events` are scheduled at their output-frame wall times and `frame` is an
output-frame index. `setup` and `warmup_ticks` run before REC. A shot can
override `preset`, `size`, `fps`, `ticks_per_frame`, `audio_unlock`,
`expect_motion`, `expect_audio`, or `max_freeze_seconds` from defaults.
Activity expectations default to false so intentional still/muted takes remain
possible. Set them true for a combat or sound demonstration: motion requires at
least 80% distinct decoded frames, and expected sound must have meaningful peak
and RMS levels. An explicit `max_freeze_seconds` bounds the longest identical
frame run. Every take reports those measurements regardless of expectations.
Its `seconds * fps` must be a whole number.

The window must be visible and not minimized: a zero-size framebuffer fails the take.

`capture_game.py` checks the recorder's receipt, then decodes the whole file
(`native_record_media.py`): H.264/AAC, size and rate, 48 kHz stereo, frame and sample
counts, timestamps and the catalog's activity expectations. The duration may differ from
the request by up to 100 ms plus one frame; the real one is recorded.

## Responsive viewport evidence

To see a game's screens at several sizes, play its scenarios with `--size` (above).
This tool is for portal releases: it also checks reserved zones.

`responsive_viewports.py` captures viewport evidence for any live game: one
launch per viewport (`--window-size`), an engine screenshot, `ui.tree` bounds,
a contact sheet and `summary.json`.

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/responsive_viewports.py --game <game-id> --portal poki
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/responsive_viewports.py --game <game-id> --viewport 640x360 --viewport phone=390x844
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/responsive_viewports.py --exe <path/to/game.exe> --cwd <launch dir>
```

- `--game <id>` resolves the game through the workspace catalog
  (`ai_studio/workspace/games.mjs list --include-private`) and launches what
  its `capture/catalog.json` names: `executable` (default
  `build/devapi-debug/bin/game.exe`) and `launch.fresh_state`,
  `launch.autosave_enabled`, `launch.args` -- the same block
  `capture_game.py` reads. A game whose CLI rejects `--fresh-state` or
  `--disable-autosave` (the PLW clients, which also need `--solo`) declares
  that in its catalog; there is no per-game code here. It launches in the game
  root with empty saves and writes to `<game root>/build/quality/responsive/`.
- `--exe` overrides the executable; `--cwd` the launch directory (default: the
  game root, else the current directory). `--fresh-state/--no-fresh-state`,
  `--autosave/--no-autosave` and repeatable `--launch-arg=--no-vsync` override
  or extend the catalog launch block. `--port` pins the DevAPI port (default: a
  free port per launch).
- `--viewport NAME=WxH` (repeatable) replaces the default 4:3, 16:9 and
  19.5:9 landscape/portrait matrix; `--landscape-only` filters it.
- `--portal <target>` checks visible `ui.tree` leaves against the target's
  `metadata.reserved_zones` (`portal_zones.py`; the Poki Pill) and exits 1 on
  overlap. Leaves at least 90% of the window wide are counted as backdrops
  (root shell, scrims) and skipped; the text and controls over them are leaves
  of their own and still checked. `--zone-ignore <id-glob>` (repeatable)
  exempts any other decorative leaf.
- `--scenario MODULE:FUNCTION` or `PATH.py:FUNCTION` runs
  `prepare(game, viewport)` after warmup and before capture, to reach a menu or
  game moment. Relative paths and modules also resolve against the game root,
  so hooks stay in the game (`--scenario tools/proof/hooks.py:open_shop`). A file from
  `devapi/scenarios/` does not fit here: its `run(game)` has another interface.
- `--audit` adds the pixel-health audit (off by default: quiet valid UI can fail
  its generic thresholds).

A bot can drive the same matrix in-process: `run_matrix(factory, viewports,
out_dir, prepare=..., portal=...)` with `devapi_client.running_game` as the
factory.

## UI monkey

`ui_monkey.py` hunts UI faults that only transitions expose: a tab clicked
twice, a window opened over a half-built HUD, the first finger after keyboard
play. Screenshots and happy-path probes pass these; players hit them.

```powershell
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/ui_monkey.py --game <game-id> --exe <debug devapi exe> --in-hand-env UI_KIT_IN_HAND --steps 200 --runs 3
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/ui_monkey.py --game <game-id> --scenario tools/proof/monkey_scenarios.py:at_trainer --viewport desktop=1280x720
node ai_studio/dev_environment/python_run.mjs ai_studio/runtime_automation/ui_monkey.py --game <game-id> --replay <out>/report.json
```

- One launch per viewport x scenario x seed; default viewports are a phone in
  portrait and landscape (`:hand`, which sets `--in-hand-env` to 1) and a
  1280x720 desktop. Launch flags come from `capture/catalog.json` as in the
  responsive sweep.
- A run is a chain of episodes: each opens the next modal scene of a seeded
  round (`game.scene.list`) or returns to the bare screen, then presses visible
  enabled `nt_button`s by mouse or finger, taps empty screen, taps keys and
  idles. Every window is visited and its buttons revisited within one stay.
- A run fails when the process exits, the DevAPI link drops, or a new
  launch-log line matches `--fail-pattern` (`NT_ASSERT` and `ERROR [ui]`).
  Use a debug build: its asserts print their expression.
- `report.json` keeps every step with concrete coordinates; `--replay` re-runs
  the first failed trace without the random source. A replay is close, not
  exact: the game runs in real time between steps.
- `--scenario` hooks (`prepare(game, viewport)`, as in the responsive sweep)
  put the game in a state the monkey would not reach alone: a trainer entered
  by key before any finger, a full inventory. Each scenario is its own run.

## Headless Chrome profiles

Every headless Chrome run gets its `--user-data-dir` from `chrome_profile.mjs`
or `chrome_profile.py`. Profiles live under `<temp>/ai-studio-chrome/`; creating
one also sweeps profiles older than a day, so a run that crashed before cleanup
does not leak for good.

```js
import { createChromeProfile } from "<studio>/ai_studio/runtime_automation/chrome_profile.mjs";
const profile = createChromeProfile("shots");
const chrome = spawn(chromePath, ["--headless=new", `--user-data-dir=${profile.dir}`, ...]);
try { /* drive the page */ } finally { await profile.dispose(chrome); }
```

```python
from chrome_profile import chrome_profile, remove_profile
with chrome_profile("shots") as profile:
    proc = subprocess.Popen([chrome, "--headless=new", f"--user-data-dir={profile}", ...])
    try: ...  # drive the page
    finally: remove_profile(profile, proc)
```

`dispose` / `remove_profile` stop Chrome and wait for the exit before deleting:
Windows refuses to delete files a live process holds, and `kill()` does not wait.

Browser GPU-process profiling (trace, sampler, stack folding):
[`browser_gpu_profiling.md`](browser_gpu_profiling.md).

## Local mock web proof

`web_local_mock_probe.mjs` connects to an isolated Chromium/Chrome page through
raw CDP using Node's built-in `WebSocket`; it has no Puppeteer dependency and
never navigates outside localhost. Start the exact local mock build's static
server, then start a fresh headless browser with a local debugging endpoint,
for example `--headless=new --remote-debugging-port=9222
--user-data-dir=<fresh-temp-dir> --use-angle=swiftshader
--enable-unsafe-swiftshader about:blank`.

The probe creates its own page target, instruments the loading hooks before any
page script runs, and enables console, exception, and network capture before
navigation. It passes only when a `release:true` local mock page receives final
progress and loading-finished through the named C-to-JS bridge functions, hides
the overlay, exposes a non-zero render canvas, stays entirely on loopback, and
reports no errors. One absolute timeout covers target creation, WebSocket/CDP
calls, navigation, polling, and cleanup.

The probe fetches `runtime-build.json` before and after the CDP session and
requires it to match both the page bootstrap and a fingerprint marker published
by the executing C/WASM module. The deterministic output remains a runtime
observation by itself; it becomes release evidence only when the game-owned
portal reporter finds the identical mechanically generated source record and a
compiled witness inside a verified release ZIP. Local and portal targets remain
different payloads: this proves a common source snapshot and real execution,
not byte equality between their target-specific WASM files. A separately
supplied ZIP hash is never treated as that binding.

## Native source-to-runtime proof

`iterate.py` proves on the feature consumer (`ai_studio/feature_testing/consumer/`), not
on a game, that an edit reaches the running program. It always calls the build, launches
a fresh process and compares a C token and a generated schema default in the live game
with the sources. CI runs `iterate.py --no-capture --json`.

- The JSON result lists each phase with its time. Codegen and link are marked
  `included-in-build` because one build command covers them.
- An edit during the run blocks the capture or marks it `invalidated-race`.
- `freshnessClaim` is true only after every check passed; a failure is JSON too.
- `--reuse` attaches to a running program and proves nothing.

`AI_STUDIO_GAME_EXE` picks the game for the low-level client helpers;
`AI_STUDIO_DEVAPI_PORT` or `NT_DEVAPI_PORT` pin a port. Without them `running_game()`
takes a free port, so parallel sessions never collide. Tools that attach to a running
game (`devapi_cli.py`, `iterate.py`) default to `17890`.

## Player gate for injected input

Wrap any `ui.click`/`input.*` interaction sequence in `DevApiClient.player_gated()`.
The player-input gate's ON->OFF edge clears all real pointer slots; without it, an
injected click can land in a non-primary slot beside a live mouse instead of the
always-free slot 0. The context manager disables the gate on enter and always
re-enables it on exit, even if the body raises:

```python
with game.player_gated():
    game.click_ui("settings/gear")
    game.wait_frames(2)
```

## Build input hashing

`ai_studio/game_tools/lib/runtime_build.mjs` (or an older game's copied
`tools/lib/runtime_build.mjs`) selects inputs and creates build records. Integrated games use `runtime_hash_tree.cjs` for synchronous streaming
hashing; standalone copies keep their game-owned implementation. Native capture
validates source proof through `native_capture_fingerprint.mjs`. Fingerprinting
uses the installed Node.js runtime and must not launch an ad-hoc fingerprint
executable.

```powershell
node --test ai_studio/game_tools/tests/runtime_hash_tree.test.mjs ai_studio/runtime_automation/native_capture_fingerprint.test.mjs
```

## Skill

Use `nt-runtime-automation` when an agent needs to collect runtime evidence,
drive DevAPI, capture screenshots/recordings, or change this module's helpers.

## Boundaries

Game-specific context and startup gates belong inside `games/<game-id>/`.
State-code generation lives inside `features/game-state/`.
