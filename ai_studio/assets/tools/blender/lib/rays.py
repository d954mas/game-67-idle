"""Ray/triangle intersection for checks that run without Blender's BVH.

The rays run in rays.c, built with the Studio's C compiler on first use."""
import ctypes
import functools
import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path

import numpy as np

SOURCE = Path(__file__).with_name("rays.c")
BUILD = Path(__file__).resolve().parents[5] / "build" / "rays"


@functools.cache
def _library():
    # Named by its source, so a rebuild never replaces a library another process has loaded.
    digest = hashlib.sha256(SOURCE.read_bytes()).hexdigest()[:16]
    path = BUILD / digest / ("rays.dll" if sys.platform == "win32" else "rays.so")
    if not path.is_file():
        compiler = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
        if not compiler:
            raise RuntimeError("the ray checks need a C compiler: install clang or set CC")
        path.parent.mkdir(parents=True, exist_ok=True)
        fresh = path.with_name(f"{os.getpid()}-{path.name}")
        # Contraction would change the last bits of a distance between machines.
        flags = ["-std=c11", "-O2", "-ffp-contract=off", "-shared", *([] if sys.platform == "win32" else ["-fPIC", "-lm"])]
        built = subprocess.run([compiler, str(SOURCE), *flags, "-o", str(fresh)], capture_output=True, text=True, errors="replace")
        if built.returncode:
            raise RuntimeError(f"{SOURCE.name} did not build with {compiler}:\n{built.stderr}")
        try:
            fresh.replace(path)
        except PermissionError:
            if not path.is_file():
                raise
    library = ctypes.CDLL(str(path))
    count, real, array = ctypes.c_int, ctypes.c_double, ctypes.c_void_p
    for function in (library.rays_first_hit, library.rays_crossings):
        function.restype = ctypes.c_bool
        function.argtypes = [array, count, array, count, array, count, real, real, array]
    return library


def triangles(points, faces):
    points = np.asarray(points, float)
    faces = np.asarray(faces, np.int64).reshape(-1, 3)
    return points[faces[:, 0]], points[faces[:, 1]], points[faces[:, 2]]


def _cast(function, origins, directions, tris, low, high, out):
    origins = np.ascontiguousarray(origins, np.float64).reshape(-1, 3)
    directions = np.ascontiguousarray(directions, np.float64)
    if directions.shape not in ((3,), origins.shape):
        raise ValueError(f"directions {directions.shape} fit neither one shared direction nor {len(origins)} rays")
    corners = np.ascontiguousarray(np.stack(tris, axis=1), np.float64)
    if not getattr(_library(), function)(origins.ctypes.data, len(origins), directions.ctypes.data,
                                         3 if directions.ndim == 2 else 0, corners.ctypes.data, len(corners),
                                         low, high, out.ctypes.data):
        raise MemoryError(function)
    return out


def first_hit(origins, directions, tris, t_min=0.0, t_max=np.inf):
    """Nearest hit distance per ray within [t_min, t_max]; inf where nothing is hit.
    `directions` is one shared (3,) direction or one per ray; distances are in its units."""
    origins = np.asarray(origins, float).reshape(-1, 3)
    out = np.full(len(origins), np.inf)
    if not len(origins) or not len(tris[0]):
        return out
    return _cast("rays_first_hit", origins, directions, tris, t_min, t_max, out)


def crossings(origins, directions, tris, t_min=0.0, tolerance=1e-9):
    """Number of surfaces each ray crosses beyond t_min: odd means the origin is inside a closed shell.
    Hits at the same distance count once: a ray through an edge or vertex shared by several
    triangles of one surface crosses that surface once."""
    origins = np.asarray(origins, float).reshape(-1, 3)
    out = np.zeros(len(origins), np.int64)
    if not len(origins) or not len(tris[0]):
        return out
    return _cast("rays_crossings", origins, directions, tris, t_min, tolerance, out)


def zbuffer(uv, depth, xs, ys, pairs=4_000_000):
    """Nearest triangle per sample of an orthographic view, as a rasteriser finds it.

    `uv` (n, 3, 2) are triangle corners in view-plane coordinates, `depth` (n, 3) their distance along
    the view; samples sit at every (xs[i], ys[j]) of two evenly spaced axes. Returns (depth, triangle)
    arrays of shape (len(ys), len(xs)), (inf, -1) where nothing covers the sample. Only the samples
    inside each triangle's bounds are tested, so the cost follows covered area, not rays x triangles."""
    nx, ny = len(xs), len(ys)
    best = np.full(nx * ny, np.inf)
    owner = np.full(nx * ny, -1, np.int64)
    if not len(uv) or not nx or not ny:
        return best.reshape(ny, nx), owner.reshape(ny, nx)
    dx = float(xs[1] - xs[0]) if nx > 1 else 1.0
    dy = float(ys[1] - ys[0]) if ny > 1 else 1.0
    lo, hi = uv.min(axis=1), uv.max(axis=1)
    i0 = np.clip(np.ceil((lo[:, 0] - xs[0]) / dx - 1e-9), 0, nx).astype(np.int64)
    i1 = np.clip(np.floor((hi[:, 0] - xs[0]) / dx + 1e-9), -1, nx - 1).astype(np.int64)
    j0 = np.clip(np.ceil((lo[:, 1] - ys[0]) / dy - 1e-9), 0, ny).astype(np.int64)
    j1 = np.clip(np.floor((hi[:, 1] - ys[0]) / dy + 1e-9), -1, ny - 1).astype(np.int64)
    width, height = np.maximum(i1 - i0 + 1, 0), np.maximum(j1 - j0 + 1, 0)
    count = width * height
    a, b, c = uv[:, 0], uv[:, 1], uv[:, 2]
    area = (b[:, 0] - a[:, 0]) * (c[:, 1] - a[:, 1]) - (b[:, 1] - a[:, 1]) * (c[:, 0] - a[:, 0])
    tris = np.flatnonzero((count > 0) & (np.abs(area) > 1e-18))
    while len(tris):
        take = tris[:max(1, int(np.searchsorted(np.cumsum(count[tris]), pairs)))]
        tris = tris[len(take):]
        tri = np.repeat(take, count[take])
        k = np.arange(len(tri)) - np.repeat(np.cumsum(count[take]) - count[take], count[take])
        i = i0[tri] + k % width[tri]
        j = j0[tri] + k // width[tri]
        px, py = xs[0] + i * dx, ys[0] + j * dy
        ta, tb, tc = a[tri], b[tri], c[tri]
        w1 = ((px - ta[:, 0]) * (tc[:, 1] - ta[:, 1]) - (py - ta[:, 1]) * (tc[:, 0] - ta[:, 0])) / area[tri]
        w2 = ((tb[:, 0] - ta[:, 0]) * (py - ta[:, 1]) - (tb[:, 1] - ta[:, 1]) * (px - ta[:, 0])) / area[tri]
        w0 = 1.0 - w1 - w2
        inside = (w0 >= -1e-9) & (w1 >= -1e-9) & (w2 >= -1e-9)
        tri, sample = tri[inside], (j * nx + i)[inside]
        z = (w0[inside] * depth[tri, 0] + w1[inside] * depth[tri, 1] + w2[inside] * depth[tri, 2])
        order = np.lexsort((z, sample))
        first = order[np.r_[True, np.diff(sample[order]) != 0]] if len(order) else order
        better = z[first] < best[sample[first]]
        best[sample[first[better]]] = z[first[better]]
        owner[sample[first[better]]] = tri[first[better]]
    return best.reshape(ny, nx), owner.reshape(ny, nx)
