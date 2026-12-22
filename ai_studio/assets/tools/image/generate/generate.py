#!/usr/bin/env python3
"""Generate one raster image with the official Codex CLI and record where it came from.

Codex runs with a read-only sandbox: its image tool stores every result under
`<CODEX_HOME>/generated_images/<thread>/`, and this script copies it from there. A file in
that folder is also the proof that the image tool ran and nothing was drawn by code.

`--cut magenta|green` asks for a flat key colour and cuts it with the key matte. `--cut plates`
asks for the subject on white, then for the same picture on black, and solves real transparency
(glass, glow, smoke) from the pair. Writes `<out>`, `<out>.provenance.json` and, when cut,
`<out stem>.source.png` (plus `<out stem>.dark.png` for plates).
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

from ai_studio.assets.tools.image.alpha_dualplate.dual_plate_alpha import build_report, extract_dual_plate_alpha
from ai_studio.assets.tools.image.alpha_dualplate.dual_plate_pair_gate import evaluate as evaluate_pair
from ai_studio.assets.tools.image.alpha_dualplate.pair_align import align_pair
from ai_studio.assets.tools.image.alpha_matte.key_matte import key_matte_cutout
from ai_studio.assets.tools.image.route.route_cutout import SCORE_THRESHOLD, soft_metrics
from ai_studio.assets.tools.lib.atomic_io import copy_file_atomic, save_image_atomic, write_json_atomic

DEFAULT_MODEL = "gpt-6.1-sol"
KEYS = {"magenta": "#FF00FF", "green": "#00FF00"}
PLATES = "plates"
# The pair is only solvable while the subject stays put, so the second plate is an edit of the first.
DARK_PLATE_PROMPT = (
    "This is a BACKGROUND-COLOR SWAP only, not a redraw. The subject is final. Output the EXACT same image "
    "pixel-for-pixel, with the ONLY change being the flat background recoloured to solid black #000000, edge to "
    "edge, no gradient, no texture, no new shadow. Keep the subject exactly as in the input: same position, scale, "
    "rotation, silhouette, internal detail, anti-aliased edges and all soft elements (glow, particles, smoke, "
    "transparency). Do NOT re-render, re-light, restyle, crop, pad, add, remove or recolour the subject."
)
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
    if cut == PLATES:
        parts.append(
            "Background: solid flat pure white #FFFFFF edge to edge, no gradient, no ground, no cast shadow. "
            "Transparent parts of the subject show that white through. Keep a margin on all sides."
        )
    elif cut:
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


def last_message(events: str) -> str:
    """Codex's own closing words, which name the reason when the image tool failed."""
    text = ""
    for line in events.splitlines():
        try:
            item = json.loads(line).get("item") or {}
        except (json.JSONDecodeError, AttributeError):
            continue
        if isinstance(item, dict) and item.get("type") == "agent_message":
            text = str(item.get("text") or text)
    return text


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
        raise GenerationError(f"codex made no image: {last_message(result.stdout) or exc}") from exc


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


def store_png(original: Path, target: Path) -> None:
    if original.suffix.lower() == ".png":
        copy_file_atomic(original, target)
    else:
        with Image.open(original) as image:
            save_image_atomic(image, target, format="PNG")


def solve_plates(light_path: Path, dark_path: Path, out: Path) -> dict[str, Any]:
    """Always writes the cutout: the pair gate also trips on a wide glow whose result is fine."""
    with Image.open(light_path) as light_file, Image.open(dark_path) as dark_file:
        light, dark = light_file.convert("RGBA"), dark_file.convert("RGBA")
    if dark.size != light.size:
        dark = dark.resize(light.size, Image.Resampling.LANCZOS)
    dx, dy, _, dark = align_pair(light, dark)
    pair = evaluate_pair(light, dark)
    result = extract_dual_plate_alpha(light, dark)
    report = build_report(result, removed_blob_pixels=0)
    if report["verdict"] != "pass":
        raise GenerationError(f"plates gave no usable alpha: {'; '.join(report['problems'])}")
    save_image_atomic(result, out, format="PNG")
    return {
        "method": "dual_plate", "shift": [dx, dy], "pair": pair["verdict"],
        "inconsistent_fraction": pair["inconsistent_fraction"],
    }


def cut_with_plates(source: Path, out: Path, *, aspect: str, model: str, timeout: int) -> dict[str, Any]:
    dark = out.with_name(f"{out.stem}.dark.png")
    instruction = build_instruction(DARK_PLATE_PROMPT, aspect=aspect, cut=None, ref_count=1)
    original, thread = run_codex(instruction, model=model, refs=[source], timeout=timeout)
    store_png(original, dark)
    return {**solve_plates(source, dark, out), "dark": {"file": dark.name, "sha256": sha256(dark), "thread": thread}}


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
    store_png(original, source)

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
    if args.cut == PLATES:
        record["cut"] = cut_with_plates(source, out, aspect=args.aspect, model=args.model, timeout=args.timeout)
    elif args.cut:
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
    parser.add_argument("--cut", choices=[*sorted(KEYS), PLATES], help="key colour to cut out, or plates for real transparency (two generations)")
    parser.add_argument("--model", default=DEFAULT_MODEL, help="Codex model that calls the image tool")
    parser.add_argument("--timeout", type=int, default=480, help="seconds")
    parser.add_argument("--force", action="store_true", help="replace an existing output")
    args = parser.parse_args(argv)
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8")
    try:
        record = generate(args, Path(os.environ.get("NT_CALLER_CWD") or Path.cwd()))
    except (GenerationError, subprocess.TimeoutExpired) as exc:
        print(f"generate: {exc}", file=sys.stderr)
        return 1
    output = record["output"]
    print(f"OK {args.out} {output['size'][0]}x{output['size'][1]} {output['mode']}")
    if record.get("cut", {}).get("pair", "pass") != "pass":
        print("NOTE the white and black pictures differ: look for ghosting and colour fringes, and run again if it shows")
    if record.get("cut", {}).get("soft"):
        print("NOTE soft edges found (glow, glass or shadow): the key matte may leave a halo; use --cut plates, or image/corridorkey on the source")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
