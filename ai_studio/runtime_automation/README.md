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

A path instead of a name plays a one-off probe: `scenario tmp/probe.py`.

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

## A session of your own

For a measurement, two copies of the game at once or a browser. Anything else, a one-off
probe included, is a scenario file: `node tools/game.mjs scenario tmp/probe.py`.

```python
with running_game(exe=exe, cwd=game_root) as game:      # devapi_client.py; empty saves
    with game.player_gated():                           # the real mouse and keyboard stay out
        game.click_ui("title/settings")
    game.result("time.wait", {"seconds": 1})            # let the window finish opening
    game.capture_screenshot("tmp/captures/settings.png")
```

- Never start `game.exe` yourself: it opens the player's real saves.
- `endpoints` and `command.describe` on the running game are the list of commands.
- One client per game: a new connection, `devapi_cli.py` included, drops the previous one.
- A click takes an element's `id_string` or `{x, y}`, Y-up; never its label.
- Key names are upper case: `ESCAPE`, `ENTER`, `ARROW_LEFT`, `A`.
- `input.click` and `input.move` are the mouse. A drag is `input.gesture`, a finger.
- `time.wait` works while time runs; in manual mode step with `time.step`.

### GPU measurements

- `perf.stats` gives the whole frame (`gpu_ms`). It says nothing about one pass: for that
  the game times its passes and has a command of its own.
- Prove a new pass timer: skip only the draws inside it, and its time must fall to almost
  zero while the frame still does other work.
- Compare on one GPU with the same scene, camera and window; run A-B, then B-A, and give
  the spread. A repeated sample number is an old result, not a new one.
- `gfx.record`, `gfx.frames` and `gfx.read` list the real GL calls and upload sizes of a
  frame. Uploaded bytes are not memory bandwidth.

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

## Video

The game records itself: `features/game-recording` writes an MP4 of the engine's frames
with the game's real sound mix. `game_video.py` is the only wrapper over it.

- In a scenario: `with game.video("name"):`.
- In a script of your own, once the game runs in real time:

  ```python
  game_video.unlock_sound(game)
  with game_video.record(game, out / "fight.mp4", fps=60, expect_motion=True) as take:
      ...  # play
  print(take["media"])
  ```

After the block the whole file is decoded and checked: H.264/AAC, window size and rate,
48 kHz stereo, frame and sample counts, timestamps and sound drift. `expect_motion` wants
at least 80% distinct frames, `expect_audio` an audible level, `max_freeze_seconds` limits
the longest run of identical frames. Needs `ffmpeg` and a window that is not minimized.
Two takes are never identical: a recording runs in real time. The checks do not judge the
picture, so look at frames from different moments. Raw engine `record.*` commands attach
no sound. In Codex run a recording with `sandbox_permissions: "require_escalated"` when
the sandbox cannot reach the game's window or audio device.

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

- `--game <id>` finds the game through the workspace catalog and runs
  `build/devapi-debug/bin/game` with `--fresh-state --disable-autosave`, in the game
  root, with empty saves. A game that starts otherwise says so in `devapi/launch.json`:

  ```json
  {"executable": "build/devapi-debug/bin/plw_client.exe", "autosave_enabled": true, "args": ["--solo"]}
  ```

  All keys are optional; `fresh_state` is the fourth. Results go to
  `<game root>/build/quality/responsive/`.
- `--exe` overrides the executable; `--cwd` the launch directory (default: the
  game root, else the current directory). `--fresh-state/--no-fresh-state`,
  `--autosave/--no-autosave` and repeatable `--launch-arg=--no-vsync` override
  or extend the launch file. `--port` pins the DevAPI port (default: a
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
  1280x720 desktop. Launch flags come from `devapi/launch.json` as in the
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

## Boundaries

Game-specific context and startup gates belong inside `games/<game-id>/`.
State-code generation lives inside `features/game-state/`.
