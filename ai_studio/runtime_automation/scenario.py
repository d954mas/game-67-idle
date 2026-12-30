#!/usr/bin/env python3
"""Play a game's scenario scripts: any DevAPI commands, screenshots and video in one repeatable run."""

from __future__ import annotations

import argparse
import importlib.util
import json
import re
import sys
import time
from collections.abc import Callable
from contextlib import contextmanager
from pathlib import Path
from typing import Any

try:
    from . import game_video
    from .devapi_client import DevApiError, running_game
except ImportError:
    import game_video  # type: ignore[no-redef]
    from devapi_client import DevApiError, running_game  # type: ignore[no-redef]

LOAD_TIMEOUT = 30.0
# Game time every scenario starts at, so a looping background is in the same phase each run.
START_SECONDS = 5.0
STEP_HZ = 60
# The UI lives only in drawn frames: a wait starts with enough of them for a click
# or key sent before it to land, and ends with enough for a window to open.
INPUT_FRAMES = 10
DRAWN_FRAMES = 30
# Between commands the game shows one still picture; uncapped it would redraw it a thousand times a second and
# overheat the GPU. Queued steps are never capped.
IDLE_FPS = 30


def parse_step(text: str) -> tuple[str, dict[str, Any]]:
    """`method`, `method {"json": 1}` or `method key=value ...`; values are JSON when they parse as it."""
    method, _, rest = text.strip().partition(" ")
    rest = rest.strip()
    if not method:
        raise ValueError("a step needs a command")
    if rest.startswith("{"):
        return method, json.loads(rest)
    params: dict[str, Any] = {}
    for pair in rest.split():
        key, separator, value = pair.partition("=")
        if not key or not separator:
            raise ValueError(f"{text!r}: expected key=value, got {pair!r}")
        try:
            params[key] = json.loads(value)
        except json.JSONDecodeError:
            params[key] = value
    return method, params


def ui_lines(tree: dict[str, Any]) -> list[str]:
    """One line per element with a name or a text; the raw tree runs to tens of kilobytes."""
    lines = []
    for node in tree.get("nodes", []):
        name = node.get("id_string") or node.get("label") or ""
        text = node.get("text") or ""
        if not node.get("visible") or not (name or text) or name.startswith("Clay__"):
            continue
        box = node.get("shown") or node.get("bounds") or {}
        place = ",".join(str(round(box.get(key, 0))) for key in ("x", "y", "w", "h"))
        off = "" if node.get("enabled", True) else " disabled"
        lines.append(f"  [{place}]{off} {name}{f' {text!r}' if text else ''}")
    return lines


def parse_sizes(text: str) -> list[str]:
    sizes = text.split(",")
    if not all(re.fullmatch(r"[1-9]\d{1,4}x[1-9]\d{1,4}", size) for size in sizes):
        raise argparse.ArgumentTypeError("expected WIDTHxHEIGHT[,WIDTHxHEIGHT...]")
    return sizes


def frame_size(path: str) -> str:
    from PIL import Image

    with Image.open(path) as image:
        return f"{image.width}x{image.height}"


def frame_is_flat(path: str) -> bool:
    from PIL import Image

    with Image.open(path) as image:
        return all(high - low < 8 for low, high in image.convert("RGB").getextrema())


def window_name(node: dict[str, Any], listed: dict[str, Any]) -> str | None:
    """The window this element is the root of. A ui-kit sheet names only its panel: `<id>/panel`."""
    name = node.get("id_string") or ""
    for candidate in (name, name.removesuffix("/panel")):
        if candidate in listed or candidate.endswith("/window"):
            return candidate
    return None


def content_outgrows(region: dict[str, Any], content: list[dict[str, Any]]) -> bool:
    boxes = [node["bounds"] for node in content if node.get("role") != "nt_scrollbar"]
    return any(max(box[at] + box[size] for box in boxes) - min(box[at] for box in boxes) > region["bounds"][size] + 1
               for at, size in (("x", "w"), ("y", "h"))) if boxes else False


def check_windows(tree: dict[str, Any], listed: dict[str, Any]) -> tuple[set[str], list[str]]:
    """Listed windows on this screen, and where the screen and the game's window list disagree."""
    nodes = tree.get("nodes", [])
    by_id = {node["id"]: node for node in nodes if "id" in node}
    shown = [node for node in nodes if node.get("visible")]
    names = [name for name in (window_name(node, listed) for node in shown) if name]
    seen = {name for name in names if name in listed}
    notes = [f"{name} is not in the list" for name in names if name not in listed]

    def chain(node: dict[str, Any] | None):
        while node:
            yield node
            node = by_id.get(node.get("parent"))

    named_modals = {up["id"] for node in shown if window_name(node, listed) for up in chain(node) if up.get("role") == "nt_modal"}
    if any(node.get("role") == "nt_modal" and node["id"] not in named_modals for node in shown):
        notes.append("a modal window has no listed name and no id ending in /window")
    for region in shown:
        if region.get("role") != "nt_scroll":
            continue
        window = next(filter(None, (window_name(up, listed) for up in chain(region))), None)
        # A region whose content fits is only a guard for small screens. Rows clipped out of it count: they are the overflow.
        content = [node for node in nodes if node.get("parent") == region["id"]]
        if window in listed and not listed[window].get("scroll") and content_outgrows(region, content):
            notes.append(f"{window} scrolls, and the lead has not allowed it: make it fit or ask")
    return seen, notes


def advance(client: Any, count: int) -> None:
    skipped = count - INPUT_FRAMES - DRAWN_FRAMES
    if skipped > 0:
        client.fast_forward(INPUT_FRAMES)
        with client.rendering_off():
            client.fast_forward(skipped)
        count = DRAWN_FRAMES
    client.fast_forward(count)


class Scenario:
    """What a scenario's `run(game)` drives. Time stands still between its calls, so a slow PC changes nothing."""

    def __init__(self, client: Any, out: Path, windows: dict[str, Any] | None = None, size: str | None = None,
                 pictures: bool = True, lift: Callable[[], bool] = lambda: False):
        self.client = client
        self.lift = lift
        self.pictures = pictures
        self.out = out
        self.size = size
        self.shots: list[Path] = []
        self.recording = False
        self.windows = windows
        self.windows_seen: set[str] = set()
        # Each disagreement with the list, and the first shot that shows it.
        self.window_notes: dict[str, str] = {}

    def do(self, command: str, **params: Any) -> Any:
        """Any DevAPI command: do("save.new_game"), do("ui.click id=title/new") or do("ui.click", id="title/new")."""
        method, parsed = parse_step(command)
        self.stay_up()
        return self.client.result(method, {**parsed, **params})

    def stay_up(self) -> None:
        """A minimized game draws nothing, so a shot or a click on it fails."""
        if not self.lift():
            return
        deadline = time.monotonic() + LOAD_TIMEOUT
        while self.client.result("view").get("fb_width", 0) < 2:
            if time.monotonic() > deadline:
                raise DevApiError("the game window stays minimized")
            time.sleep(0.02)

    def wait(self, seconds: float) -> None:
        """Let the game play for this much game time; a long wait passes undrawn, in an instant."""
        if self.recording:
            self.do("time.wait", seconds=seconds)
        else:
            self.frames(round(seconds * STEP_HZ))

    def frames(self, count: int) -> None:
        self.stay_up()
        if self.recording:
            self.client.wait_frames(count)
        else:
            advance(self.client, count)

    def wait_for(self, element: str) -> dict[str, Any]:
        """Play on until the UI element is on screen and enabled."""
        deadline = time.monotonic() + LOAD_TIMEOUT
        while True:
            try:
                node = self.do("ui.element", id=element)
                if node.get("visible", True) and node.get("enabled", True):
                    return node
                reason = "it is hidden or disabled"
            except DevApiError as error:
                reason = str(error)
            if time.monotonic() > deadline:
                raise DevApiError(f"{element!r} did not appear: {reason}\n" + "\n".join(self.elements()))
            self.frames(5)

    def click(self, element: str, settle: float = 0.5) -> None:
        """Wait for the element, click it and let the screen settle."""
        self.wait_for(element)
        self.do("ui.click", id=element)
        self.wait(settle)

    def elements(self) -> list[str]:
        try:
            return ui_lines(self.do("ui.tree"))
        except DevApiError as error:
            return [str(error)]

    def shot(self, name: str) -> Path:
        path = self.out / f"{name}.png"
        if self.pictures:
            self.take(path)
        if self.windows is not None:
            seen, notes = check_windows(self.do("ui.tree"), self.windows)
            self.windows_seen |= seen
            for note in notes:
                self.window_notes.setdefault(note, f"{self.out.name}/{name}")
        return path

    def take(self, path: Path) -> None:
        self.stay_up()
        self.client.capture_framebuffer(output=str(path))
        if frame_is_flat(str(path)):
            raise DevApiError(f"shot {path.stem!r} is one flat color: {path}")
        if self.size and frame_size(str(path)) != self.size:
            raise DevApiError(f"the picture is {frame_size(str(path))}, not {self.size}: the game ignores --window-size, or the screen is too small")
        self.shots.append(path)

    @contextmanager
    def video(self, name: str, fps: int = 60):
        """Record what happens inside the block, with the game's sound; it plays in real time.

        Needs `features/game-recording` in the game.
        """
        if not self.pictures:
            yield self.out / f"{name}.mp4"
            return
        if "game.record.start" not in self.client.endpoint_methods():
            raise DevApiError("this game has no video recorder; install features/game-recording")
        path = self.out / f"{name}.mp4"
        self.do("time.set_mode", mode="run")
        self.do("time.set_fps", fps=fps)
        self.recording = True
        try:
            game_video.unlock_sound(self.client)
            with game_video.record(self.client, path, fps=fps):
                yield path
            print(f"  video: {path}")
        finally:
            self.recording = False
            self.do("time.set_mode", mode="manual")
            self.do("time.set_fps", fps=IDLE_FPS)


def window_lifter(pid: int) -> Callable[[], bool]:
    """Brings the game's window back when the player minimizes it; behind the others, so as not to disturb them."""
    if sys.platform != "win32":
        return lambda: False
    try:
        from . import capture_window
    except ImportError:
        import capture_window  # type: ignore[no-redef]
    window = capture_window.find_window_for_pid(pid)
    return lambda: capture_window.lift_minimized(window)


def load(path: Path) -> Any:
    # The game's folder must not fill with bytecode caches.
    sys.dont_write_bytecode = True
    # Scenarios of one game share helpers from a module beside them.
    sys.path.insert(0, str(path.resolve().parent))
    spec = importlib.util.spec_from_file_location(f"scenario_{path.stem}", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    if not callable(getattr(module, "run", None)):
        raise ValueError(f"{path} has no run(game)")
    return module


def wait_for_first_screen(client: Any) -> None:
    """Load in fixed steps, then play up to START_SECONDS: how long loading took must not show."""
    client.result("time.set_mode", {"mode": "manual"})
    client.result("time.set_fps", {"fps": IDLE_FPS})
    deadline = time.monotonic() + LOAD_TIMEOUT
    while True:
        client.result("time.step", {"count": 1})
        try:
            if client.result("ui.tree").get("nodes"):
                break
        except DevApiError as error:
            # A game that draws its interface without the engine UI has no tree to wait for.
            if "no UI context registered" in str(error):
                break
            if "not rendered a frame yet" not in str(error):
                raise
        if time.monotonic() > deadline:
            raise DevApiError("the game showed no screen")
    left = START_SECONDS - client.result("frame.current")["time"]
    advance(client, max(0, round(left * STEP_HZ)))


def load_windows(path: Path | None) -> dict[str, Any] | None:
    """The game's window list by id; none when the game keeps no list."""
    if path is None or not path.is_file():
        return None
    return {window["id"]: window for window in json.loads(path.read_text(encoding="utf-8"))["windows"]}


def play(path: Path, exe: Path, out: Path, windows: dict[str, Any] | None = None, size: str | None = None,
         pictures: bool = True) -> Scenario:
    module = load(path)
    out.mkdir(parents=True, exist_ok=True)
    for old in [*out.glob("*.png"), *out.glob("*.mp4")]:
        old.unlink()
    with running_game(exe=str(exe), cwd=str(exe.parent), fresh_state=False, autosave_enabled=True, empty_saves=True,
                      window_size=size, extra_args=list(getattr(module, "ARGS", [])), startup_timeout=LOAD_TIMEOUT) as client:
        # Thirty drawn frames outlast the usual five seconds when another program holds the GPU.
        client.sock.settimeout(LOAD_TIMEOUT)
        # The player's mouse and keyboard must not steer the run.
        client.result("input.set_player_enabled", {"enabled": False})
        wait_for_first_screen(client)
        # Without the world the GPU draws only the interface, which clicks still need.
        if not pictures and "world.draw" in client.endpoint_methods():
            client.result("world.draw", {"on": False})
        game = Scenario(client, out, windows, size, pictures, window_lifter(client.process_id))
        module.run(game)
        # Nothing in the throwaway saves is worth an orderly shutdown.
        client.process.kill()
        client.process.wait()
        return game


def contact_sheet(shots: list[Path], out: Path, columns: int = 3, width: int = 640) -> Path:
    from PIL import Image, ImageDraw

    tiles = []
    for path in shots:
        with Image.open(path) as image:
            tiles.append(image.convert("RGB").resize((width, round(width * image.height / image.width))))
    columns = min(columns, len(tiles))
    label = 18
    row = max(tile.height for tile in tiles) + label
    sheet = Image.new("RGB", (columns * width, row * -(-len(tiles) // columns)))
    draw = ImageDraw.Draw(sheet)
    for index, (path, tile) in enumerate(zip(shots, tiles)):
        x, y = index % columns * width, index // columns * row
        draw.text((x + 4, y + 3), path.relative_to(out.parent).with_suffix("").as_posix(), fill="white")
        sheet.paste(tile, (x, y + label))
    sheet.save(out)
    return out


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--windows", type=Path, help="the game's window list, compared with every shot")
    parser.add_argument("--all", action="store_true", help="these are all the scenarios: name the listed windows none of them showed")
    parser.add_argument("--size", type=parse_sizes, default=[None], help="play each scenario at every one of these window sizes: WxH[,WxH...]")
    parser.add_argument("--no-pictures", action="store_true", help="play the steps and their asserts only: no shots, no video, and no world drawn in a game that has world.draw")
    parser.add_argument("scenarios", type=Path, nargs="+")
    args = parser.parse_args(argv)
    out = args.out.resolve()
    windows = load_windows(args.windows)
    windows_seen: set[str] = set()
    window_notes: dict[str, str] = {}
    shots: list[Path] = []
    failed = 0
    for path in args.scenarios:
        by_size: list[list[Path]] = []
        for size in args.size:
            started = time.monotonic()
            target = out / path.stem / size if size else out / path.stem
            label = f"{path.stem} {size}" if size else path.stem
            try:
                game = play(path, args.exe, target, windows, size, not args.no_pictures)
            # A broken script must not hide how the other scenarios went.
            except Exception as error:
                failed += 1
                print(f"FAIL {label}: {type(error).__name__}: {error}")
                continue
            by_size.append(game.shots)
            windows_seen |= game.windows_seen
            for note, where in game.window_notes.items():
                window_notes.setdefault(note, f"{path.stem}/{where}" if size else where)
            print(f"ok   {label}: {len(game.shots)} shots in {time.monotonic() - started:.1f}s, {target}")
        # One screen at every size makes a row of the sheet.
        shots += [shot for row in zip(*by_size) for shot in row]
    if len(shots) > 1:
        print(f"sheet: {contact_sheet(shots, out / 'sheet.png', len(args.size) if len(args.size) > 1 else 3)}")
    # Advice, not a gate: a window can be new work that the list has yet to catch up with.
    if args.windows and windows is None:
        print(f"window list: none, so no window was compared ({args.windows})")
    for note, where in window_notes.items():
        print(f"window list: {note} ({where})")
    unseen = [name for name in windows or {} if name not in windows_seen]
    if args.all and unseen:
        print(f"window list: no scenario showed {', '.join(unseen)}")
    return 1 if failed else 0


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    raise SystemExit(main())
