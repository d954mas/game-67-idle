#!/usr/bin/env python3
"""Rotate an image's hue by 180 degrees: magenta <-> green, alpha untouched.

CorridorKey's checkpoint keys green only, so a magenta source is rotated before it runs and
rotated back afterwards. The rotation is its own inverse.
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[5]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from ai_studio.assets.tools.lib.atomic_io import save_image_atomic


def _rgb01_to_hsv(rgb01: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Standard RGB->HSV (H in degrees [0,360), S/V in [0,1]) — the same algorithm
    cv2.cvtColor(..., COLOR_RGB2HSV) implements for float32 input."""
    r, g, b = rgb01[..., 0], rgb01[..., 1], rgb01[..., 2]
    cmax = np.maximum(np.maximum(r, g), b)
    cmin = np.minimum(np.minimum(r, g), b)
    delta = cmax - cmin
    safe_delta = np.where(delta == 0, 1.0, delta)

    hue_r = 60.0 * (((g - b) / safe_delta) % 6.0)
    hue_g = 60.0 * (((b - r) / safe_delta) + 2.0)
    hue_b = 60.0 * (((r - g) / safe_delta) + 4.0)
    hue = np.where(cmax == r, hue_r, np.where(cmax == g, hue_g, hue_b))
    hue = np.where(delta == 0, 0.0, hue) % 360.0

    safe_cmax = np.where(cmax == 0, 1.0, cmax)
    sat = np.where(cmax == 0, 0.0, delta / safe_cmax)
    val = cmax
    return hue, sat, val


def _hsv_to_rgb01(hue: np.ndarray, sat: np.ndarray, val: np.ndarray) -> np.ndarray:
    """Inverse of _rgb01_to_hsv — the same algorithm cv2.cvtColor(..., COLOR_HSV2RGB)
    implements for float32 input."""
    c = val * sat
    x = c * (1.0 - np.abs(((hue / 60.0) % 2.0) - 1.0))
    m = val - c

    sector = (np.floor(hue / 60.0).astype(np.int64) % 6)[..., None]
    zeros = np.zeros_like(c)
    r_opts = np.stack([c, x, zeros, zeros, x, c], axis=-1)
    g_opts = np.stack([x, c, c, x, zeros, zeros], axis=-1)
    b_opts = np.stack([zeros, zeros, x, c, c, x], axis=-1)

    r_prime = np.take_along_axis(r_opts, sector, axis=-1)[..., 0]
    g_prime = np.take_along_axis(g_opts, sector, axis=-1)[..., 0]
    b_prime = np.take_along_axis(b_opts, sector, axis=-1)[..., 0]
    return np.stack([r_prime + m, g_prime + m, b_prime + m], axis=-1)


def hue_rotate_180_rgb01(rgb01: np.ndarray) -> np.ndarray:
    """Rotate hue by +180 degrees, value-preserving (S and V untouched): magenta (hue 300) <-> green (hue 120). Grayscale
    pixels (r==g==b, S=0) are hue-stable and pass through unchanged."""
    hue, sat, val = _rgb01_to_hsv(np.clip(rgb01, 0.0, 1.0).astype(np.float32))
    hue = (hue + 180.0) % 360.0
    return np.clip(_hsv_to_rgb01(hue, sat, val), 0.0, 1.0)


def hue_shift_image(image: Image.Image) -> Image.Image:
    """Rotate ONLY the RGB hue of `image` by 180 degrees. If the image carries an alpha
    channel it is copied through BYTE-EXACT (read straight from the source array, never
    derived from the float HSV round trip) — CorridorKey's alpha estimate must never be
    touched by the color shim. Serves BOTH shim directions (see module docstring)."""
    has_alpha = image.mode in ("RGBA", "LA") or "transparency" in image.info
    rgba = image.convert("RGBA")
    array = np.asarray(rgba)
    rgb01 = array[..., :3].astype(np.float32) / 255.0
    rotated01 = hue_rotate_180_rgb01(rgb01)
    rotated_u8 = np.clip(np.round(rotated01 * 255.0), 0, 255).astype(np.uint8)
    if has_alpha:
        out = np.dstack([rotated_u8, array[..., 3]])  # original alpha, byte-exact
        return Image.fromarray(out, "RGBA")
    return Image.fromarray(rotated_u8, "RGB")


def main() -> int:
    parser = argparse.ArgumentParser(description="Rotate hue by 180 degrees, keeping alpha.")
    parser.add_argument("--image", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    with Image.open(args.image) as image:
        save_image_atomic(hue_shift_image(image), args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
