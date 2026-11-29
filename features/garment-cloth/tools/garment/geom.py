"""Optional C11 geometry accelerator loaded from garment_host.dll (tools/host/garment_geom.c).

Every function here has an exact pure-Python counterpart in sim.py, body.py, and colliders.py; if the library is
absent, unbuilt, or GARMENT_NO_C=1 is set, `available()` is False and callers run the Python implementation.
"""
import ctypes
import os
from pathlib import Path

import numpy as np

FEATURE = Path(__file__).resolve().parents[2]
STUDIO = FEATURE.parents[1]
LIBRARY = STUDIO / "ai_studio/feature_testing/consumer/build/feature-verify/_garment_cloth/garment_host.dll"

_LIB = None
_TRIED = False


def _load():
    global _LIB, _TRIED
    if _TRIED:
        return _LIB
    _TRIED = True
    if os.environ.get("GARMENT_NO_C") == "1":
        return None
    path = Path(os.environ.get("GARMENT_HOST") or LIBRARY)
    if not path.is_file():
        return None
    try:
        lib = ctypes.CDLL(str(path))
        dp = ctypes.POINTER(ctypes.c_double)
        ip = ctypes.POINTER(ctypes.c_int32)
        up = ctypes.POINTER(ctypes.c_uint8)
        lib.gh_winding.argtypes = [dp, ctypes.c_int, dp, ctypes.c_int, dp]
        lib.gh_winding.restype = ctypes.c_bool
        lib.gh_closest_surface.argtypes = [dp, ctypes.c_int, dp, ctypes.c_int, ip, ctypes.c_int, ip, dp, dp]
        lib.gh_closest_surface.restype = ctypes.c_bool
        lib.gh_reach_violation.argtypes = [dp, ctypes.c_int, dp, ctypes.c_int, ip, ctypes.c_int, dp, ctypes.c_double,
                                           up, ctypes.c_bool, dp]
        lib.gh_reach_violation.restype = ctypes.c_bool
        lib.gh_body_penetration.argtypes = [dp, ctypes.c_int, dp, ctypes.c_int, ip, ctypes.c_int, ctypes.c_double, dp]
        lib.gh_body_penetration.restype = ctypes.c_bool
        lib.gh_inside_closed.argtypes = [dp, ctypes.c_int, dp, ctypes.c_int, ip, ctypes.c_int, up]
        lib.gh_inside_closed.restype = ctypes.c_bool
        lib.gh_improve_mesh_quality.argtypes = [dp, ctypes.c_int, ip, ctypes.c_int, dp, ctypes.c_int, ctypes.c_int,
                                                ctypes.c_double]
        lib.gh_improve_mesh_quality.restype = ctypes.c_bool
        lib.gh_give_way.argtypes = [dp, dp, dp, ctypes.c_int, dp, dp, dp, ctypes.c_int, ctypes.c_double,
                                    ctypes.c_double, ctypes.c_double, dp, ctypes.c_int, ctypes.c_int, dp]
        lib.gh_give_way.restype = ctypes.c_bool
    except (OSError, AttributeError):
        return None
    _LIB = lib
    return _LIB


def available():
    return _load() is not None


def winding(points, triangles):
    lib = _load()
    if lib is None:
        return None
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    tris = np.ascontiguousarray(triangles, np.float64).reshape(-1, 3, 3)
    out = np.empty(len(pts), np.float64)
    ok = lib.gh_winding(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                        tris.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(tris),
                        out.ctypes.data_as(ctypes.POINTER(ctypes.c_double)))
    return out if ok else None


def closest_surface(points, vertices, faces):
    lib = _load()
    if lib is None:
        return None
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    verts = np.ascontiguousarray(vertices, np.float64).reshape(-1, 3)
    f = np.ascontiguousarray(faces, np.int32).reshape(-1, 3)
    out_face = np.empty(len(pts), np.int32)
    out_bary = np.empty((len(pts), 3), np.float64)
    out_dist = np.empty(len(pts), np.float64)
    ok = lib.gh_closest_surface(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                                verts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(verts),
                                f.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(f),
                                out_face.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)),
                                out_bary.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
                                out_dist.ctypes.data_as(ctypes.POINTER(ctypes.c_double)))
    if not ok:
        return None
    return out_face.astype(np.int64), out_bary, out_dist


def reach_violation(points, vertices, faces, r, thickness, rim_faces=None, closed=False):
    lib = _load()
    if lib is None:
        return None
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    verts = np.ascontiguousarray(vertices, np.float64).reshape(-1, 3)
    f = np.ascontiguousarray(faces, np.int32).reshape(-1, 3)
    rad = np.ascontiguousarray(r, np.float64).reshape(len(pts))
    rim = None if rim_faces is None else np.ascontiguousarray(np.asarray(rim_faces, bool), np.uint8).reshape(len(f))
    rim_ptr = None if rim is None else rim.ctypes.data_as(ctypes.POINTER(ctypes.c_uint8))
    out = np.empty(len(pts), np.float64)
    ok = lib.gh_reach_violation(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                                verts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(verts),
                                f.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(f),
                                rad.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), float(thickness),
                                rim_ptr, bool(closed), out.ctypes.data_as(ctypes.POINTER(ctypes.c_double)))
    return out if ok else None


def body_penetration(points, vertices, faces, threshold=0.0):
    """Exact penetration depth (> threshold, else 0.0) inside a closed body mesh via C11 BVH + winding."""
    lib = _load()
    if lib is None:
        return None
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    verts = np.ascontiguousarray(vertices, np.float64).reshape(-1, 3)
    f = np.ascontiguousarray(faces, np.int32).reshape(-1, 3)
    out = np.empty(len(pts), np.float64)
    ok = lib.gh_body_penetration(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                                 verts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(verts),
                                 f.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(f), float(threshold),
                                 out.ctypes.data_as(ctypes.POINTER(ctypes.c_double)))
    return out if ok else None


def inside_closed(points, vertices, faces):
    """Exact boolean inside mask on a proven closed, outward-facing mesh via C11 BVH ray-winding."""
    lib = _load()
    if lib is None:
        return None
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    verts = np.ascontiguousarray(vertices, np.float64).reshape(-1, 3)
    f = np.ascontiguousarray(faces, np.int32).reshape(-1, 3)
    out = np.empty(len(pts), np.uint8)
    ok = lib.gh_inside_closed(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                              verts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(verts),
                              f.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(f),
                              out.ctypes.data_as(ctypes.POINTER(ctypes.c_uint8)))
    return out.astype(bool) if ok else None


def improve_mesh_quality(points, faces, source_points=None, iterations=8, min_crease_cos=0.65):
    """Exact C11 equivalent of sheet.py improve_mesh_quality."""
    lib = _load()
    if lib is None:
        return None
    pts = np.ascontiguousarray(points, np.float64).copy().reshape(-1, 3)
    tris = np.ascontiguousarray(faces, np.int32).copy().reshape(-1, 3)
    if len(tris) < 2:
        return pts, tris
    src = None if source_points is None else np.ascontiguousarray(source_points, np.float64).reshape(-1, 3)
    src_ptr = None if src is None else src.ctypes.data_as(ctypes.POINTER(ctypes.c_double))
    n_src = 0 if src is None else len(src)
    ok = lib.gh_improve_mesh_quality(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                                     tris.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(tris),
                                     src_ptr, n_src, int(iterations), float(min_crease_cos))
    return (pts, tris) if ok else None


def give_way(y_near, x_near, m_near, y_skin, x_skin, area_skin, length, cone_ra, cone_rb, cuts, steps):
    lib = _load()
    if lib is None:
        return False, None
    yn = np.ascontiguousarray(y_near, np.float64).reshape(-1)
    xn = np.ascontiguousarray(x_near, np.float64).reshape(-1)
    mn = np.ascontiguousarray(m_near, np.float64).reshape(-1)
    ys = np.ascontiguousarray(y_skin, np.float64).reshape(-1)
    xs = np.ascontiguousarray(x_skin, np.float64).reshape(-1)
    ar = np.ascontiguousarray(area_skin, np.float64).reshape(-1)
    ct = np.ascontiguousarray(cuts, np.float64).reshape(-1)
    if not (len(yn) == len(xn) == len(mn) and len(ys) == len(xs) == len(ar) and len(ct) > 0):
        return False, None
    out = np.empty(4, np.float64)
    dp = ctypes.POINTER(ctypes.c_double)
    found = lib.gh_give_way(yn.ctypes.data_as(dp), xn.ctypes.data_as(dp), mn.ctypes.data_as(dp), len(yn),
                            ys.ctypes.data_as(dp), xs.ctypes.data_as(dp), ar.ctypes.data_as(dp), len(ys),
                            float(length), float(cone_ra), float(cone_rb), ct.ctypes.data_as(dp), len(ct), int(steps),
                            out.ctypes.data_as(dp))
    return True, (tuple(float(v) for v in out) if found else None)
