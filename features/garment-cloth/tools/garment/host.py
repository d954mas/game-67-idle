"""C11 offline geometry (garment_geom) and runtime host (garment_host), plus shader transfer.

`garment_geom` is built on every native platform (Windows and Linux) and provides exact double-precision BVH winding,
closest surface, penetration, mesh quality and collider give-way kernels. `garment_host` steps the shipped cloth
solver offline for corrective bakes and full-clip G11 verification.
"""
import ctypes
import os
import sys
from pathlib import Path

import numpy as np
from scipy.optimize import linprog

FEATURE = Path(__file__).resolve().parents[2]
STUDIO = FEATURE.parents[1]
_BUILD_DIR = STUDIO / "ai_studio/feature_testing/consumer/build/feature-verify/_garment_cloth"
_GEOM_NAME = "garment_geom.dll" if sys.platform == "win32" else ("libgarment_geom.dylib" if sys.platform == "darwin" else "libgarment_geom.so")
GEOM_LIBRARY = _BUILD_DIR / _GEOM_NAME
HOST_LIBRARY = _BUILD_DIR / ("garment_host.dll" if sys.platform == "win32" else "libgarment_host.so")
BUILD_CMD = "node ai_studio/feature_testing/run.mjs"

SIM_HZ = 180
POSE_HZ = 30
CONVEX_PLANES = 48
METRICS = ("finite", "steps", "max_strain", "max_displacement_m", "max_distance_excess_m", "backstop_depth_m",
           "held_depth_m", "held_vertices", "penetration_m")

_GEOM_LIB = None
_HOST_LIBS = {}


def _geom():
    global _GEOM_LIB
    if _GEOM_LIB is not None:
        return _GEOM_LIB
    path = Path(os.environ.get("GARMENT_GEOM") or GEOM_LIBRARY)
    if not path.is_file():
        raise FileNotFoundError(f"{path}: garment_geom library not built; build with `{BUILD_CMD}` or set GARMENT_GEOM")
    lib = ctypes.CDLL(str(path))
    dp = ctypes.POINTER(ctypes.c_double)
    ip = ctypes.POINTER(ctypes.c_int32)
    up = ctypes.POINTER(ctypes.c_uint8)
    vp = ctypes.c_void_p
    i, b, d = ctypes.c_int, ctypes.c_bool, ctypes.c_double
    sigs = {
        "gh_bvh_create": (vp, [dp, i, ip, i]),
        "gh_bvh_destroy": (None, [vp]),
        "gh_bvh_closest_surface": (b, [vp, dp, i, ip, dp, dp]),
        "gh_bvh_reach_violation": (b, [vp, dp, i, dp, d, dp]),
        "gh_bvh_body_penetration": (b, [vp, dp, i, d, dp]),
        "gh_bvh_inside_closed": (b, [vp, dp, i, up]),
        "gh_winding": (b, [dp, i, dp, i, dp]),
        "gh_closest_surface": (b, [dp, i, dp, i, ip, i, ip, dp, dp]),
        "gh_reach_violation": (b, [dp, i, dp, i, ip, i, dp, d, dp]),
        "gh_body_penetration": (b, [dp, i, dp, i, ip, i, d, dp]),
        "gh_inside_closed": (b, [dp, i, dp, i, ip, i, up]),
        "gh_improve_mesh_quality": (b, [dp, i, ip, i, dp, i, i, d]),
        "gh_give_way": (b, [dp, dp, dp, i, dp, dp, dp, i, d, d, d, dp, i, i, dp]),
    }
    for name, (restype, argtypes) in sigs.items():
        fn = getattr(lib, name)
        fn.restype, fn.argtypes = restype, argtypes
    _GEOM_LIB = lib
    return lib


class MeshBvh:
    """Persistent C11 AABB BVH over a triangle mesh so repeated queries amortize the tree build."""

    def __init__(self, vertices, faces):
        self._lib = _geom()
        verts = np.ascontiguousarray(vertices, np.float64).reshape(-1, 3)
        f = np.ascontiguousarray(faces, np.int32).reshape(-1, 3)
        self._handle = self._lib.gh_bvh_create(verts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(verts),
                                               f.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(f))
        if not self._handle:
            raise ValueError("gh_bvh_create failed (empty or out-of-range faces)")

    def close(self):
        if getattr(self, "_handle", None):
            self._lib.gh_bvh_destroy(self._handle)
            self._handle = None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def __del__(self):
        self.close()

    def closest_surface(self, points):
        pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
        out_face = np.empty(len(pts), np.int32)
        out_bary = np.empty((len(pts), 3), np.float64)
        out_dist = np.empty(len(pts), np.float64)
        ok = self._lib.gh_bvh_closest_surface(self._handle, pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
                                              len(pts), out_face.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)),
                                              out_bary.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
                                              out_dist.ctypes.data_as(ctypes.POINTER(ctypes.c_double)))
        if not ok:
            raise RuntimeError("gh_bvh_closest_surface failed")
        return out_face.astype(np.int64), out_bary, out_dist

    def reach_violation(self, points, r, thickness):
        pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
        rad = np.ascontiguousarray(r, np.float64).reshape(len(pts))
        out = np.empty(len(pts), np.float64)
        ok = self._lib.gh_bvh_reach_violation(self._handle, pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
                                              len(pts), rad.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
                                              float(thickness), out.ctypes.data_as(ctypes.POINTER(ctypes.c_double)))
        if not ok:
            raise RuntimeError("gh_bvh_reach_violation failed")
        return out

    def body_penetration(self, points, threshold=0.0):
        pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
        out = np.empty(len(pts), np.float64)
        ok = self._lib.gh_bvh_body_penetration(self._handle, pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
                                               len(pts), float(threshold),
                                               out.ctypes.data_as(ctypes.POINTER(ctypes.c_double)))
        if not ok:
            raise RuntimeError("gh_bvh_body_penetration failed")
        return out

    def inside_closed(self, points):
        pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
        out = np.empty(len(pts), np.uint8)
        ok = self._lib.gh_bvh_inside_closed(self._handle, pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
                                            len(pts), out.ctypes.data_as(ctypes.POINTER(ctypes.c_uint8)))
        if not ok:
            raise RuntimeError("gh_bvh_inside_closed failed")
        return out.astype(bool)


def winding(points, triangles):
    lib = _geom()
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    tris = np.ascontiguousarray(triangles, np.float64).reshape(-1, 3, 3)
    out = np.empty(len(pts), np.float64)
    if not lib.gh_winding(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                          tris.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(tris),
                          out.ctypes.data_as(ctypes.POINTER(ctypes.c_double))):
        raise RuntimeError("gh_winding failed")
    return out


def closest_surface(points, vertices, faces):
    lib = _geom()
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    verts = np.ascontiguousarray(vertices, np.float64).reshape(-1, 3)
    f = np.ascontiguousarray(faces, np.int32).reshape(-1, 3)
    out_face = np.empty(len(pts), np.int32)
    out_bary = np.empty((len(pts), 3), np.float64)
    out_dist = np.empty(len(pts), np.float64)
    if not lib.gh_closest_surface(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                                  verts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(verts),
                                  f.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(f),
                                  out_face.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)),
                                  out_bary.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
                                  out_dist.ctypes.data_as(ctypes.POINTER(ctypes.c_double))):
        raise RuntimeError("gh_closest_surface failed")
    return out_face.astype(np.int64), out_bary, out_dist


def reach_violation(points, vertices, faces, r, thickness):
    lib = _geom()
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    verts = np.ascontiguousarray(vertices, np.float64).reshape(-1, 3)
    f = np.ascontiguousarray(faces, np.int32).reshape(-1, 3)
    rad = np.ascontiguousarray(r, np.float64).reshape(len(pts))
    out = np.empty(len(pts), np.float64)
    if not lib.gh_reach_violation(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                                  verts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(verts),
                                  f.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(f),
                                  rad.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), float(thickness),
                                  out.ctypes.data_as(ctypes.POINTER(ctypes.c_double))):
        raise RuntimeError("gh_reach_violation failed")
    return out


def body_penetration(points, vertices, faces, threshold=0.0):
    lib = _geom()
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    verts = np.ascontiguousarray(vertices, np.float64).reshape(-1, 3)
    f = np.ascontiguousarray(faces, np.int32).reshape(-1, 3)
    out = np.empty(len(pts), np.float64)
    if not lib.gh_body_penetration(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                                   verts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(verts),
                                   f.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(f), float(threshold),
                                   out.ctypes.data_as(ctypes.POINTER(ctypes.c_double))):
        raise RuntimeError("gh_body_penetration failed")
    return out


def inside_closed(points, vertices, faces):
    lib = _geom()
    pts = np.ascontiguousarray(points, np.float64).reshape(-1, 3)
    verts = np.ascontiguousarray(vertices, np.float64).reshape(-1, 3)
    f = np.ascontiguousarray(faces, np.int32).reshape(-1, 3)
    out = np.empty(len(pts), np.uint8)
    if not lib.gh_inside_closed(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                                verts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(verts),
                                f.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(f),
                                out.ctypes.data_as(ctypes.POINTER(ctypes.c_uint8))):
        raise RuntimeError("gh_inside_closed failed")
    return out.astype(bool)


def improve_mesh_quality(points, faces, source_points=None, iterations=8, min_crease_cos=0.65):
    lib = _geom()
    pts = np.ascontiguousarray(points, np.float64).copy().reshape(-1, 3)
    tris = np.ascontiguousarray(faces, np.int32).copy().reshape(-1, 3)
    if len(tris) < 2:
        return pts, tris
    src = None if source_points is None else np.ascontiguousarray(source_points, np.float64).reshape(-1, 3)
    src_ptr = None if src is None else src.ctypes.data_as(ctypes.POINTER(ctypes.c_double))
    n_src = 0 if src is None else len(src)
    if not lib.gh_improve_mesh_quality(pts.ctypes.data_as(ctypes.POINTER(ctypes.c_double)), len(pts),
                                       tris.ctypes.data_as(ctypes.POINTER(ctypes.c_int32)), len(tris),
                                       src_ptr, n_src, int(iterations), float(min_crease_cos)):
        raise RuntimeError("gh_improve_mesh_quality failed")
    return pts, tris


def give_way(y_near, x_near, m_near, y_skin, x_skin, area_skin, length, cone_ra, cone_rb, cuts, steps):
    lib = _geom()
    yn = np.ascontiguousarray(y_near, np.float64).reshape(-1)
    xn = np.ascontiguousarray(x_near, np.float64).reshape(-1)
    mn = np.ascontiguousarray(m_near, np.float64).reshape(-1)
    ys = np.ascontiguousarray(y_skin, np.float64).reshape(-1)
    xs = np.ascontiguousarray(x_skin, np.float64).reshape(-1)
    ar = np.ascontiguousarray(area_skin, np.float64).reshape(-1)
    ct = np.ascontiguousarray(cuts, np.float64).reshape(-1)
    if not (len(yn) == len(xn) == len(mn) and len(ys) == len(xs) == len(ar) and len(ct) > 0):
        return None
    out = np.empty(4, np.float64)
    dp = ctypes.POINTER(ctypes.c_double)
    found = lib.gh_give_way(yn.ctypes.data_as(dp), xn.ctypes.data_as(dp), mn.ctypes.data_as(dp), len(yn),
                            ys.ctypes.data_as(dp), xs.ctypes.data_as(dp), ar.ctypes.data_as(dp), len(ys),
                            float(length), float(cone_ra), float(cone_rb), ct.ctypes.data_as(dp), len(ct), int(steps),
                            out.ctypes.data_as(dp))
    return tuple(float(v) for v in out) if found else None


class Convex(ctypes.Structure):
    _fields_ = [("plane_count", ctypes.c_int), ("planes", ctypes.c_float * (CONVEX_PLANES * 4))]


def convex(planes):
    """A ClothConvex from (n, d) rows, inside where n . x + d <= 0."""
    planes = np.asarray(planes, np.float32).reshape(-1, 4)
    if not 1 <= len(planes) <= CONVEX_PLANES:
        raise ValueError(f"a convex has 1..{CONVEX_PLANES} planes, not {len(planes)}")
    out = Convex(len(planes))
    out.planes[:planes.size] = planes.ravel().tolist()
    return out


def raised(planes, height):
    """The convex moved up by height (m)."""
    planes = np.array(planes, float).reshape(-1, 4)
    planes[:, 3] -= planes[:, 1] * height
    return planes


def top(planes):
    """The highest point's height of a bounded convex."""
    planes = np.asarray(planes, float).reshape(-1, 4)
    found = linprog([0, -1, 0], A_ub=planes[:, :3], b_ub=-planes[:, 3], bounds=[(None, None)] * 3)
    if not found.success:
        raise ValueError("the convex is empty or unbounded upward")
    return float(found.x[1])


class Skeleton:
    """Joint names in preorder with parent indices, as the engine's skeleton orders them; `nodes` are the GLB nodes."""

    def __init__(self, names, parents, nodes=None):
        self.names, self.parents = list(names), np.asarray(parents, np.int64)
        self.nodes = list(nodes) if nodes is not None else None
        if any(p >= j for j, p in enumerate(self.parents)):
            raise ValueError("parents must precede their joints")

    @classmethod
    def from_glb(cls, glb, skin=0):
        joints = set(glb.json["skins"][skin]["joints"])
        names, parents, nodes = [], [], []
        stack = [(r, -1) for r in reversed(glb.roots())]
        while stack:
            node, parent = stack.pop()
            if node in joints:
                nodes.append(node)
                names.append(glb.name(node))
                parents.append(parent)
                parent = len(nodes) - 1
            stack.extend((c, parent) for c in reversed(glb.nodes[node].get("children", [])))
        return cls(names, parents, nodes)

    def pose(self, world):
        """(joints, 4, 4) model-space matrices from a {node: 4x4} world of the GLB."""
        return np.stack([world[n] for n in self.nodes])


def rest_pose(glb, skeleton):
    return skeleton.pose(glb.world_rest())


def clip_pose(glb, clip, t, skeleton, anim=0):
    """The model posed by a clip file's channels (matched by node name) at time t."""
    return skeleton.pose(glb.posed_world(clip.channels(anim), t))


def _quat(m):
    trace = np.trace(m)
    if trace > 0:
        s = 2.0 * np.sqrt(trace + 1.0)
        q = [(m[2, 1] - m[1, 2]) / s, (m[0, 2] - m[2, 0]) / s, (m[1, 0] - m[0, 1]) / s, 0.25 * s]
    else:
        i = int(np.argmax(np.diag(m)))
        j, k = (i + 1) % 3, (i + 2) % 3
        s = 2.0 * np.sqrt(1.0 + m[i, i] - m[j, j] - m[k, k])
        q = [0.0, 0.0, 0.0, (m[k, j] - m[j, k]) / s]
        q[i], q[j], q[k] = 0.25 * s, (m[j, i] + m[i, j]) / s, (m[k, i] + m[i, k]) / s
    q = np.array(q)
    return q / np.linalg.norm(q)


def _matrix(t, q, s):
    x, y, z, w = q
    r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                  [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                  [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    m = np.eye(4)
    m[:3, :3] = r * s
    m[:3, 3] = t
    return m


def locals_of(pose, skeleton):
    """Parent-local (t, q, s) of every joint of a model-space pose."""
    out = []
    for j, p in enumerate(skeleton.parents):
        local = pose[j] if p < 0 else np.linalg.inv(pose[p]) @ pose[j]
        s = np.linalg.norm(local[:3, :3], axis=0)
        r = local[:3, :3] / s
        if np.linalg.det(r) < 0:
            s[0], r[:, 0] = -s[0], -r[:, 0]
        out.append((local[:3, 3].copy(), _quat(r), s))
    return out


def ramp(a, b, u, skeleton):
    """Pose a fraction u from a to b: local rotations slerped, translations and scales lerped, then FK."""
    out = np.empty_like(a)
    for j, ((ta, qa, sa), (tb, qb, sb)) in enumerate(zip(locals_of(a, skeleton), locals_of(b, skeleton))):
        if np.dot(qa, qb) < 0:
            qb = -qb
        angle = np.arccos(min(1.0, float(np.dot(qa, qb))))
        q = qa + u * (qb - qa) if angle < 1e-6 else (np.sin((1 - u) * angle) * qa + np.sin(u * angle) * qb) / np.sin(angle)
        local = _matrix(ta + u * (tb - ta), q / np.linalg.norm(q), sa + u * (sb - sa))
        p = skeleton.parents[j]
        out[j] = local if p < 0 else out[p] @ local
    return out


def _host_library(path=None):
    resolved = Path(path or os.environ.get("GARMENT_HOST") or HOST_LIBRARY).resolve()
    cached = _HOST_LIBS.get(resolved)
    if cached is not None:
        return cached
    if not resolved.is_file():
        raise FileNotFoundError(f"{resolved}: garment_host library not built; build with `{BUILD_CMD}` or set GARMENT_HOST")
    lib = ctypes.CDLL(str(resolved))
    f, i, b, p = ctypes.POINTER(ctypes.c_float), ctypes.c_int, ctypes.c_bool, ctypes.c_void_p
    signatures = {
        "gh_load": (p, [ctypes.c_char_p, ctypes.c_uint32, i, ctypes.POINTER(ctypes.c_char_p), ctypes.POINTER(ctypes.c_uint16)]),
        "gh_free": (None, [p]), "gh_piece_count": (i, [p]), "gh_piece_vertices": (i, [p, i]),
        "gh_step": (b, [p, f, f, ctypes.c_float, b, b, b, ctypes.POINTER(Convex), i, ctypes.c_float, ctypes.c_float, f]),
        "gh_positions": (b, [p, i, f]), "gh_reference": (b, [p, i, f]), "gh_backstop": (b, [p, i, f]),
        "gh_records": (i, [p, f]), "gh_metrics": (b, [p, f]), "gh_corrective_count": (i, [p]),
        "gh_corrective": (b, [p, i, i, f]),
    }
    for name, (restype, argtypes) in signatures.items():
        getattr(lib, name).restype, getattr(lib, name).argtypes = restype, argtypes
    _HOST_LIBS[resolved] = lib
    return lib


class Host:
    """One cooked outfit on one skeleton in the garment_host library."""

    def __init__(self, blob, skeleton, library=None):
        self.lib = _host_library(library)
        self.skeleton = skeleton
        names = (ctypes.c_char_p * len(skeleton.names))(*[n.encode("utf-8") for n in skeleton.names])
        parents = np.where(skeleton.parents < 0, 0xFFFF, skeleton.parents).astype(np.uint16)
        self.blob = bytes(blob)
        self.handle = self.lib.gh_load(self.blob, len(self.blob), len(skeleton.names), names,
                                       parents.ctypes.data_as(ctypes.POINTER(ctypes.c_uint16)))
        if not self.handle:
            raise ValueError("garment_host refused the blob or the skeleton (missing joints, or parents out of order)")
        self.vertices = [self.lib.gh_piece_vertices(self.handle, p) for p in range(self.lib.gh_piece_count(self.handle))]

    def close(self):
        if self.handle:
            self.lib.gh_free(self.handle)
            self.handle = None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    @property
    def corrective_count(self):
        return self.lib.gh_corrective_count(self.handle)

    def step(self, pose, dt, reset=False, convexes=(), render=True, measure=True, world=None, scale=1.0, bias=0.0,
             weights=None):
        rows = np.ascontiguousarray(np.asarray(pose, float)[:, :3, :4], np.float32)
        if rows.shape[0] != len(self.skeleton.names):
            raise ValueError("the pose has another joint count than the skeleton")
        shapes = (Convex * max(1, len(convexes)))(*[convex(c) for c in convexes])
        frame = None if world is None else np.ascontiguousarray(world, np.float32).T.ravel()
        if weights is not None:
            weights = np.ascontiguousarray(weights, np.float32)
            if weights.shape != (self.corrective_count,):
                raise ValueError(f"the blob has {self.corrective_count} correctives, not {weights.shape} weights")
        pointer = lambda a: None if a is None else a.ctypes.data_as(ctypes.POINTER(ctypes.c_float))
        ok = self.lib.gh_step(self.handle, pointer(rows), pointer(frame), float(dt), bool(reset), bool(render),
                              bool(measure), shapes, len(convexes), float(scale), float(bias), pointer(weights))
        if not ok:
            raise RuntimeError("garment_host: the update failed (non-finite state or invalid input)")

    def positions(self, piece):
        out = np.zeros((self.vertices[piece], 3), np.float32)
        if not self.lib.gh_positions(self.handle, piece, out.ctypes.data_as(ctypes.POINTER(ctypes.c_float))):
            raise RuntimeError("no state before the first update")
        return out.astype(float)

    def reference(self, piece):
        out = np.zeros((self.vertices[piece], 6), np.float32)
        if not self.lib.gh_reference(self.handle, piece, out.ctypes.data_as(ctypes.POINTER(ctypes.c_float))):
            raise RuntimeError("no reference before the first update")
        return out[:, :3].astype(float), out[:, 3:].astype(float)

    def backstop(self, piece):
        out = np.zeros((self.vertices[piece], 2), np.float32)
        if not self.lib.gh_backstop(self.handle, piece, out.ctypes.data_as(ctypes.POINTER(ctypes.c_float))):
            raise RuntimeError("no backstop before the first update")
        return out.astype(float)

    def records(self):
        out = np.zeros((sum(self.vertices), 12), np.float32)
        if self.lib.gh_records(self.handle, out.ctypes.data_as(ctypes.POINTER(ctypes.c_float))) != len(out):
            raise RuntimeError("no records before a rendered update")
        return out.reshape(-1, 3, 4).astype(float)

    def metrics(self):
        out = (ctypes.c_float * len(METRICS))()
        self.lib.gh_metrics(self.handle, out)
        return dict(zip(METRICS, list(out)))

    def set_corrective(self, piece, index, delta, direction, backstop):
        shape = np.ascontiguousarray(np.concatenate([np.reshape(delta, (-1, 3)), np.reshape(direction, (-1, 3)),
                                                     np.reshape(backstop, (-1, 2))], 1), np.float32)
        if shape.shape != (self.vertices[piece], 8):
            raise ValueError(f"piece {piece} has {self.vertices[piece]} vertices, the shape {len(shape)}")
        if not self.lib.gh_corrective(self.handle, piece, index, shape.ctypes.data_as(ctypes.POINTER(ctypes.c_float))):
            raise ValueError(f"no piece {piece} or corrective {index}")


def run(host, poses, convexes, dt=1 / POSE_HZ, reset=False, bias=0.0, weights=None):
    for k, (pose, shapes) in enumerate(zip(poses, convexes)):
        host.step(pose, 0.0 if reset and k == 0 else dt, reset=reset and k == 0, convexes=shapes, bias=bias,
                  weights=weights)


def bake(host, rest, key, rising=(), fixed=(), settle_in_s=0.5, ramp_s=1.0, rise_s=0.5, settle_s=2.0, hz=POSE_HZ,
         thickness=0.0, max_distance_bias=0.0):
    """Drape cloth into a key pose: settle at rest, slerp ramp to key, raise rising convexes, settle frozen."""
    bias = max_distance_bias
    fixed = [np.asarray(c, float) for c in fixed]
    frames = lambda seconds: max(1, int(round(seconds * hz)))
    run(host, [rest] * (frames(settle_in_s) + 1), [fixed] * (frames(settle_in_s) + 1), 1 / hz, reset=True, bias=bias)
    n = frames(ramp_s)
    run(host, [ramp(rest, key, (k + 1) / n, host.skeleton) for k in range(n)], [fixed] * n, 1 / hz, bias=bias)
    if rising:
        lowest = min(host.positions(p)[:, 1].min() for p in range(len(host.vertices)))
        drop = [max(0.0, top(c) - lowest + thickness) for c in rising]
        n = frames(rise_s)
        for k in range(n):
            u = (k + 1) / n
            host.step(key, 1 / hz, convexes=fixed + [raised(c, -(1 - u) * d) for c, d in zip(rising, drop)], bias=bias)
    n = frames(settle_s)
    run(host, [key] * n, [fixed + [np.asarray(c, float) for c in rising]] * n, 1 / hz, bias=bias)
    return [host.positions(p) for p in range(len(host.vertices))]


def skin_matrices(decoded, pose, skeleton):
    """Per blob bone: joint model matrix x inverse bind, (bones, 4, 4)."""
    index = {name: j for j, name in enumerate(skeleton.names)}
    out = []
    for name, inverse in decoded["bones"]:
        m = np.eye(4)
        m[:3] = np.asarray(inverse, float).reshape(3, 4)
        out.append(np.asarray(pose[index[name]], float) @ m)
    return np.stack(out)


def blended(piece, matrices):
    skin = piece["skin"]
    return np.einsum("vk,vkij->vij", skin["weight"].astype(float), matrices[skin["bone"].astype(int)])


def deltas(decoded, pose, skeleton, settled, directions):
    """Rest-space corrective deltas (position (V, 3), body direction (V, 3)) per piece; kinematic vertices stay 0."""
    matrices = skin_matrices(decoded, pose, skeleton)
    out = []
    for p, piece in enumerate(decoded["pieces"]):
        m = blended(piece, matrices)
        rest = np.asarray(piece["mesh"]["rest"], float)
        direction = np.asarray(piece["direction"], float)
        free = (np.asarray(piece["mesh"]["max_distance"]) > 0)[:, None]
        linear = np.linalg.inv(m[:, :3, :3])
        local = np.einsum("vij,vj->vi", linear, np.asarray(settled[p], float) - m[:, :3, 3])
        turned = np.einsum("vij,vj->vi", linear, np.asarray(directions[p], float))
        turned /= np.linalg.norm(turned, axis=1, keepdims=True)
        out.append((np.where(free, local - rest, 0.0), np.where(free, turned - direction, 0.0)))
    return out


def _rotate(q, d):
    x, y, z, w = q.T
    t = 2.0 * np.column_stack([y * d[:, 2] - z * d[:, 1], z * d[:, 0] - x * d[:, 2], x * d[:, 1] - y * d[:, 0]])
    return d + w[:, None] * t + np.cross(q[:, :3], t)


def render_positions(skinned, rest, binding, records):
    """Shader transfer in numpy matching shaders/garment/garment.glsl: render positions from sim vertex frames."""
    out = np.array(skinned, float)
    if binding is None:
        return out
    g = np.asarray(binding).astype(np.uint32)
    lo, hi = g[:, 0] | (g[:, 1] << 16), g[:, 2] | (g[:, 3] << 16)
    if np.any((g.any(axis=1)) & ((hi >> 31) == 0)):
        raise ValueError("_GARMENT rows other than the 3-vertex form are not drawn by this transfer")
    ids = np.column_stack([lo & 0x7FF, (lo >> 11) & 0x7FF, hi & 0x7FF]).astype(np.intp)
    weights = np.column_stack([(lo >> 22) & 0x3FF, (hi >> 11) & 0x3FF, (hi >> 21) & 0x3FF]) / 1023.0
    used = weights.sum(1)
    rows = np.flatnonzero(used > 0)
    if not len(rows):
        return out
    if ids[rows].max() > len(records):
        raise ValueError("_GARMENT names a sim vertex outside the records")
    w = np.where(ids[rows] > 0, weights[rows], 0.0) / used[rows, None]
    r = records[np.maximum(ids[rows] - 1, 0)]
    q = np.stack([r[:, :, 0, 3], r[:, :, 1, 3], r[:, :, 2, 0], r[:, :, 2, 1]], axis=2)
    first = q[np.arange(len(rows)), np.argmax(w > 0, axis=1)]
    q = q * np.where(np.einsum("nkj,nj->nk", q, first) < 0, -1.0, 1.0)[:, :, None]
    blend = np.einsum("nk,nkj->nj", w, q)
    length = np.linalg.norm(blend, axis=1, keepdims=True)
    blend = np.where(length > 1e-6, blend / np.maximum(length, 1e-6), [0.0, 0.0, 0.0, 1.0])
    current = np.einsum("nk,nkj->nj", w, r[:, :, 0, :3])
    bind = np.einsum("nk,nkj->nj", w, r[:, :, 1, :3])
    cloth = current + _rotate(blend, np.asarray(rest, float)[rows] - bind)
    share = used[rows, None]
    out[rows] = share * cloth + np.maximum(0.0, 1.0 - share) * out[rows]
    return out
