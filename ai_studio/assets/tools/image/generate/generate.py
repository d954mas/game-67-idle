#!/usr/bin/env python3
"""Generate one raster image with the official Codex CLI and record where it came from.

Codex runs with a read-only sandbox: its image tool stores every result under
`<CODEX_HOME>/generated_images/<thread>/`, and this script copies it from there. A file in
that folder is also the proof that the image tool ran and nothing was drawn by code.

With `--cut` the image is requested on a flat key colour and cut out with the key matte.
Writes `<out>`, `<out stem>.source.png` when cut, and `<out>.provenance.json`.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[5]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from ai_studio.assets.tools.image.alpha_matte.key_matte import key_matte_cutout
from ai_studio.assets.tools.image.route.route_cutout import SCORE_THRESHOLD, soft_metrics
from ai_studio.assets.tools.lib.atomic_io import copy_file_atomic, save_image_atomic, write_json_atomic

DEFAULT_MODEL = "gpt-6.1-sol"
KEYS = {"magenta": "#FF00FF", "green": "#00FF00"}
IMAGE_SUFFIXES = {".png", ".jpg", ".jpeg", ".webp"}


class GenerationError(RuntimeError):
    pass


def build_instruction(prompt: str, *, aspect: str, cut: str | None, ref_count: int) -> str:
    parts = [
        "Call your built-in image generation tool exactly once to create one raster image, then stop.",
        "Do not run commands, copy files, or draw with code, SVG or a script.",
        f"Aspect ratio: {aspect}.",
    ]
    if ref_count:
        parts.append(f"The {ref_count} attached image(s) are references; pass them to the image tool.")
    if cut:
        parts.append(
            f"Background: solid flat pure {cut} {KEYS[cut]} edge to edge, no gradient, no ground, "
            f"no cast shadow; never use {cut} inside the subject. Keep a margin on all sides."
        )
    parts.append(f"Image description: {prompt}")
    return "\n".join(parts)


def build_command(codex: str, *, model: str, refs: list[Path], workdir: Path) -> list[str]:
    command = [codex, "exec"]
    for ref in refs:
        command += ["-i", str(ref)]
    # The prompt goes through stdin: the Windows .cmd shim cuts an argument at a newline.
    return command + [
        "-m", model, "-s", "read-only", "--ephemeral", "--ignore-user-config",
        "--skip-git-repo-check", "--json", "-C", str(workdir), "-",
    ]


def thread_id(events: str) -> str:
    for line in events.splitlines():
        try:
            event = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(event, dict) and event.get("type") == "thread.started" and event.get("thread_id"):
            return str(event["thread_id"])
    raise GenerationError("codex reported no thread id")


def generated_image(codex_home: Path, thread: str) -> Path:
    folder = codex_home / "generated_images" / thread
    images = [p for p in folder.glob("*") if p.suffix.lower() in IMAGE_SUFFIXES] if folder.is_dir() else []
    if not images:
        raise GenerationError(f"codex made no image: nothing in {folder}")
    return max(images, key=lambda p: p.stat().st_mtime)


def run_codex(instruction: str, *, model: str, refs: list[Path], timeout: int) -> tuple[Path, str]:
    codex = shutil.which("codex")
    if not codex:
        raise GenerationError("codex CLI is not on PATH")
    with tempfile.TemporaryDirectory(prefix="nt-imagegen-") as workdir:
        result = subprocess.run(
            build_command(codex, model=model, refs=refs, workdir=Path(workdir)),
            input=instruction, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout,
        )
    if result.returncode != 0:
        raise GenerationError(f"codex exited {result.returncode}: {(result.stderr or result.stdout).strip()[-600:]}")
    thread = thread_id(result.stdout)
    home = Path(os.environ.get("CODEX_HOME") or Path.home() / ".codex")
    try:
        return generated_image(home, thread), thread
    except GenerationError as exc:
        raise GenerationError(f"{exc}\n{result.stdout.strip()[-600:]}") from exc


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def border_key(image: Image.Image) -> tuple[int, int, int]:
    """Median border colour: a key that is a few steps off makes flat background read as soft."""
    rgb = np.asarray(image.convert("RGB"))
    border = np.concatenate([rgb[0], rgb[-1], rgb[:, 0], rgb[:, -1]])
    return tuple(int(value) for value in np.median(border, axis=0))


def cut_out(source: Path, out: Path) -> dict[str, Any]:
    with Image.open(source) as opened:
        image = opened.convert("RGB")
    key = border_key(image)
    # The matte works at 512 px by default, which leaves a stepped edge on a larger image.
    save_image_atomic(key_matte_cutout(image, key, max_dim=max(image.size)), out, format="PNG")
    score = soft_metrics(image, key)["soft_score"]
    return {"method": "key_matte", "key": list(key), "soft_score": score, "soft": score >= SCORE_THRESHOLD}


def generate(args: argparse.Namespace, base: Path) -> dict[str, Any]:
    out = (base / args.out).resolve()
    if out.suffix.lower() != ".png":
        raise GenerationError("--out must end in .png")
    if out.exists() and not args.force:
        raise GenerationError(f"{out} exists; pass --force to replace it")
    refs = [(base / ref).resolve() for ref in args.ref]
    missing = [str(ref) for ref in refs if not ref.is_file()]
    if missing:
        raise GenerationError(f"reference not found: {', '.join(missing)}")

    instruction = build_instruction(args.prompt, aspect=args.aspect, cut=args.cut, ref_count=len(refs))
    original, thread = run_codex(instruction, model=args.model, refs=refs, timeout=args.timeout)

    out.parent.mkdir(parents=True, exist_ok=True)
    source = out.with_name(f"{out.stem}.source.png") if args.cut else out
    if original.suffix.lower() == ".png":
        copy_file_atomic(original, source)
    else:
        with Image.open(original) as image:
            save_image_atomic(image, source, format="PNG")

    record: dict[str, Any] = {
        "schema": "ai_studio.generated_image.v1",
        "origin": "ai",
        "tool": "codex exec, built-in image generation",
        "model": args.model,
        "thread": thread,
        "generated": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "prompt": args.prompt,
        "instruction": instruction,
        "refs": [{"file": ref.name, "sha256": sha256(ref)} for ref in refs],
        "source": {"file": source.name, "sha256": sha256(source)},
    }
    if args.cut:
        record["cut"] = cut_out(source, out)
    with Image.open(out) as image:
        record["output"] = {"file": out.name, "sha256": sha256(out), "size": list(image.size), "mode": image.mode}
    write_json_atomic(out.with_name(f"{out.name}.provenance.json"), record)
    return record


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Generate one raster image with the official Codex CLI.")
    parser.add_argument("--prompt", required=True)
    parser.add_argument("--out", required=True, help="output .png")
    parser.add_argument("--ref", action="append", default=[], help="reference image; repeatable")
    parser.add_argument("--aspect", default="1:1")
    parser.add_argument("--cut", choices=sorted(KEYS), help="request a flat key background and cut it out")
    parser.add_argument("--model", default=DEFAULT_MODEL, help="Codex model that calls the image tool")
    parser.add_argument("--timeout", type=int, default=480, help="seconds")
    parser.add_argument("--force", action="store_true", help="replace an existing output")
    args = parser.parse_args(argv)
    try:
        record = generate(args, Path(os.environ.get("NT_CALLER_CWD") or Path.cwd()))
    except (GenerationError, subprocess.TimeoutExpired) as exc:
        print(f"generate: {exc}", file=sys.stderr)
        return 1
    output = record["output"]
    print(f"OK {args.out} {output['size'][0]}x{output['size'][1]} {output['mode']}")
    if record.get("cut", {}).get("soft"):
        print("NOTE soft edges found (glow, glass or shadow): the key matte may leave a halo; see image/route/README.md")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
