#!/usr/bin/env python3
"""Launch a native DevAPI game, drive it with a few commands, save one frame, close it."""

from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

try:
    from .devapi_client import DevApiError, running_game
except ImportError:
    from devapi_client import DevApiError, running_game  # type: ignore[no-redef]


def parse_step(text: str) -> tuple[str, dict[str, Any]]:
    """`method`, `method {"json": 1}` or `method key=value ...`; values are JSON when they parse as it."""
    method, _, rest = text.strip().partition(" ")
    rest = rest.strip()
    if not method:
        raise ValueError("--do needs a command")
    if rest.startswith("{"):
        return method, json.loads(rest)
    params: dict[str, Any] = {}
    for pair in rest.split():
        key, separator, value = pair.partition("=")
        if not key or not separator:
            raise ValueError(f"--do {text!r}: expected key=value, got {pair!r}")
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


def ask(game: Any, method: str, params: dict[str, Any]) -> Any:
    """A game answers DevAPI while it still loads; UI commands need its first drawn screen."""
    deadline = time.monotonic() + 20.0
    while True:
        try:
            return game.result(method, params)
        except DevApiError as error:
            if "not rendered a frame yet" not in str(error) or time.monotonic() > deadline:
                raise
            game.wait_frames(5)


def frame_is_flat(path: str) -> bool:
    from PIL import Image

    with Image.open(path) as image:
        return all(high - low < 8 for low, high in image.convert("RGB").getextrema())


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--frames", type=int, default=30, help="frames to wait before the shot")
    parser.add_argument("--do", action="append", default=[], metavar="STEP", help="DevAPI command, in order")
    parser.add_argument("--arg", action="append", default=[], help="argument for the game itself")
    args = parser.parse_args(argv)
    steps = [parse_step(text) for text in args.do]

    started = time.monotonic()
    # Not every game knows --fresh-state, and all of them keep saves under these
    # roots: an empty one gives a fresh game and leaves the player's saves alone.
    with tempfile.TemporaryDirectory(prefix="game-shot-", ignore_cleanup_errors=True) as profile:
        roots = {name: profile for name in ("LOCALAPPDATA", "APPDATA", "XDG_DATA_HOME", "XDG_CONFIG_HOME")}
        with running_game(exe=str(args.exe), cwd=str(args.exe.parent), fresh_state=False, autosave_enabled=True,
                          extra_args=args.arg, env_overrides=roots, startup_timeout=30.0) as game:
            ready = time.monotonic()
            for method, params in steps:
                if method == "frame.wait":
                    game.wait_frames(int(params.get("frames", 1)))
                    continue
                if method.startswith(("ui.", "input.")):
                    with game.player_gated():
                        answer = ask(game, method, params)
                        game.wait_frames(1)
                else:
                    answer = ask(game, method, params)
                if method == "ui.tree" and isinstance(answer, dict):
                    print("\n".join(["ui.tree: [x,y,w,h] name 'text'", *ui_lines(answer)]))
                    continue
                print(f"{method}: {json.dumps(answer, ensure_ascii=False)[:20000]}")
            game.wait_frames(args.frames)
            path = game.capture_framebuffer(output=str(args.out.resolve()))
            # Nothing in the throwaway profile is worth an orderly shutdown.
            game.process.kill()
            game.process.wait()
    if frame_is_flat(path):
        print("warning: the frame is one flat color")
    print(f"shot: {path} (game ready in {ready - started:.1f}s, {time.monotonic() - started:.1f}s in all)")
    return 0


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    try:
        raise SystemExit(main())
    except (DevApiError, ValueError, OSError) as error:
        print(f"shot failed: {error}", file=sys.stderr)
        raise SystemExit(1)
