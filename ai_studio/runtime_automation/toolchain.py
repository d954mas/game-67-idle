"""The engine's pinned build tools for Python scripts; ai_studio/game_tools/lib/toolchain.mjs is the same for node."""
from __future__ import annotations

import os
import re
from pathlib import Path

_ENGINE = Path(__file__).resolve().parents[2] / "external" / "neotolis-engine"


def pinned_versions() -> dict[str, str]:
    text = (_ENGINE / ".toolchain-versions").read_text(encoding="utf-8")
    return dict(re.findall(r"^([A-Z0-9_]+)=(\S+)", text, re.MULTILINE))


def use_pinned_toolchain() -> None:
    """Pinned clang, CMake and Ninja first on PATH, pinned Emscripten in EMSDK. Elsewhere than Windows the image brings its own."""
    if os.name != "nt":
        return
    pins, root = pinned_versions(), Path.home() / ".neotolis" / "toolchain"
    dirs = [str(root / f"llvm-{pins['LLVM_VERSION']}" / "bin"), str(root / f"cmake-{pins['CMAKE_VERSION']}" / "bin"),
            str(root / f"ninja-{pins['NINJA_VERSION']}")]
    missing = [path for path in dirs if not Path(path).is_dir()]
    if missing:
        raise RuntimeError(f"missing {missing[0]}: run python external/neotolis-engine/scripts/setup_toolchain.py")
    rest = [path for path in os.environ.get("PATH", "").split(os.pathsep) if path not in dirs]
    os.environ["PATH"] = os.pathsep.join([*dirs, *rest])
    emsdk = root / f"emsdk-{pins['EMSDK_VERSION']}"
    if emsdk.is_dir() and os.environ.get("EMSDK") != str(emsdk):
        os.environ.update(EMSDK=str(emsdk), EM_CONFIG=str(emsdk / ".emscripten"))
        # They name the Python and Node of the emsdk activated machine-wide.
        for name in ("EMSDK_PYTHON", "EMSDK_NODE"):
            os.environ.pop(name, None)
