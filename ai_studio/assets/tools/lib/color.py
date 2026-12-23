from __future__ import annotations

import argparse
from typing import Any

import numpy as np
from PIL import Image

RGB = tuple[int, int, int]

# One color-distance-to-key metric for every call site: Chebyshev (max |delta
# channel|), not Euclidean. Chebyshev is the keyer's own metric (key_matte.py,
# chroma_key_alpha.py), so it is the convention every call site converges on here.


def key_distance(pixels: Any, key: RGB | Any) -> Any:
    """Chebyshev (max absolute per-channel delta) color distance from every
    pixel to ``key``. Vectorized over numpy arrays whose last axis holds RGB(A)
    channels -- only the first 3 channels are compared, so RGBA arrays can be
    passed directly. ``pixels`` and ``key`` must already be in the same numeric
    scale (both 0-255, or both caller-normalized to 0-1); this function does
    not rescale either input."""
    key_array = np.asarray(key, dtype=np.float64)
    rgb = np.asarray(pixels, dtype=np.float64)[..., :3]
    return np.max(np.abs(rgb - key_array), axis=-1)


def estimate_border_key(
    image: Image.Image,
    *,
    alpha_threshold: int = 0,
    fallback: RGB = (255, 0, 255),
) -> RGB:
    """Most-common (mode) opaque border color.

    Border-key estimation must not be duplicated with DIVERGENT
    semantics -- if some call sites used mode and others median, the same sheet
    could resolve to different keys depending on which copy ran. This is the
    one convention every in-scope call site converges on: the mode of the
    border ring's opaque pixels. Mode is more robust than a median to
    a border that's 99% flat key + a few stray anti-aliased/art-bleed pixels:
    the exact key color still wins outright, where a median could drift.
    """
    array = np.asarray(image.convert("RGBA"), dtype=np.uint8)
    border = np.concatenate([array[0, :, :], array[-1, :, :], array[:, 0, :], array[:, -1, :]], axis=0)
    opaque = border[border[:, 3] > alpha_threshold]
    if opaque.size == 0:
        return fallback
    rgb = opaque[:, :3]
    colors, counts = np.unique(rgb, axis=0, return_counts=True)
    key = colors[int(np.argmax(counts))]
    return int(key[0]), int(key[1]), int(key[2])
