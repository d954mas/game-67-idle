"""Body collider fitting (round cones per body segment) and CLI (`python -m garment.colliders`).

All positions are in rest model space (Y-up metres). Each cone rides its segment's first joint and clears every
cloth reference sample that passes reach_violation (`g4_failing`).
"""
from dataclasses import dataclass, field
import hashlib
import json
import math
import os
import runpy
import sys
import tempfile
import time
from pathlib import Path

import numpy as np
from scipy.optimize import minimize

from . import body as B
from . import host as H
from . import mesh as M

SCHEMA = "garment.colliders.v1"
REST = "rest"
SHAPES_MAX = 64
STEPS = 40
CUTS = np.linspace(0.0, 0.5, 6)
RESOLUTION_M = 1e-6


def round_cone_distance(points, a, b, ra, rb):
    p = np.asarray(points, float)
    a, b = np.asarray(a, float), np.asarray(b, float)
    pa = p - a
    ba = b - a
    length = np.sqrt(np.sum(ba * ba, axis=-1))
    u = ba / np.maximum(length, 1e-12)[..., None]
    y = np.sum(pa * u, axis=-1)
    x = np.linalg.norm(pa - y[..., None] * u, axis=-1)
    return profile_distance(y, x, length, ra, rb)


def profile_distance(y, x, length, ra, rb):
    da = np.hypot(x, y) - ra
    db = np.hypot(x, y - length) - rb
    len2 = length * length
    dr = ra - rb
    proper = (len2 > 1e-12) & (dr * dr < len2)
    length = np.maximum(length, 1e-12)
    side = np.sqrt(np.maximum(len2 - dr * dr, 0.0))
    s = (-x * dr + y * side) / length
    mid = (x * side + y * dr) / length - ra
    out = np.where(s <= 0, da, np.where(s >= side, db, mid))
    return np.where(proper, out, da if ra >= rb else db)


@dataclass
class Segment:
    name: str
    joints: tuple


def segments_from(doc):
    out = []
    for row in doc["segments"]:
        joints = tuple(row["joints"])
        if len(joints) != 2 or joints[0] == joints[1]:
            raise ValueError(f"segment {row.get('name')!r}: needs two different joints")
        out.append(Segment(str(row["name"]), joints))
    names = [s.name for s in out]
    if len(set(names)) != len(names) or any("/" in n or "." in n for n in names):
        raise ValueError("segment names must be unique and hold no '/' or '.'")
    return out


class Rig:
    def __init__(self, joints, rest_positions):
        self.joints = list(joints)
        self.rest = np.asarray(rest_positions, float).reshape(len(self.joints), 3)

    @classmethod
    def from_glb(cls, glb):
        rest = glb.world_rest()
        joints = glb.skin_joints()
        return cls(joints, [rest[glb.node_index(j)][:3, 3] for j in joints])

    def index(self, joint):
        if joint not in self.joints:
            raise ValueError(f"joint {joint!r} is not a skin joint of the body")
        return self.joints.index(joint)

    def position(self, joint):
        return self.rest[self.index(joint)]


def clip_poses(glb, joints, clips):
    ibm = glb.inverse_binds()
    out = [(REST, np.zeros(1), M.skin_matrices(glb, joints, ibm, M.rest_worlds(glb)))]
    for name, path in clips:
        animation = M.load(path)
        times = animation.key_times()
        out.append((name, times, M.skin_matrices(glb, joints, ibm, M.clip_worlds(glb, animation, times))))
    return out


@dataclass
class Piece:
    id: str
    rest: np.ndarray
    faces: np.ndarray
    r: np.ndarray
    weights: np.ndarray
    thickness: float


def pieces_from_blob(blob, joints):
    from garment_blob import decode
    decoded = decode(blob)
    index = [list(joints).index(name) for name, _ in decoded["bones"]]
    out = []
    for p in decoded["pieces"]:
        rest = np.asarray(p["mesh"]["rest"], float)
        w = np.zeros((len(rest), len(joints)))
        bones = np.asarray(p["skin"]["bone"], int)
        np.add.at(w, (np.arange(len(rest))[:, None], np.asarray(index)[bones]), np.asarray(p["skin"]["weight"], float))
        faces = np.asarray(p["mesh"]["faces"].tolist(), np.int64).reshape(-1, 3)
        out.append(Piece(p["id"], rest, faces, np.asarray(p["mesh"]["max_distance"], float), w,
                         float(p["material"]["thickness"])))
    return out


@dataclass
class Sphere:
    name: str
    bone: str
    center: np.ndarray
    radius: float


@dataclass
class ColliderSet:
    spheres: list
    cones: list
    log: list = field(default_factory=list)

    def shapes(self):
        joined = {i for c in self.cones for i in c}
        return [tuple(c) for c in self.cones] + [(i, i) for i in range(len(self.spheres)) if i not in joined]

    def segment(self, shape):
        name = self.spheres[shape[0]].name
        return name.split("/")[0].split(".")[0]

    def posed(self, rig, matrices):
        matrices = np.asarray(matrices, float).reshape(-1, len(rig.joints), 4, 4)
        out = np.zeros((len(matrices), len(self.spheres), 3))
        for i, s in enumerate(self.spheres):
            m = matrices[:, rig.index(s.bone)]
            out[:, i] = np.einsum("fab,b->fa", m[:, :3, :], np.r_[s.center, 1.0])
        return out

    def distance(self, points, centres):
        points = np.asarray(points, float)
        best = np.full(points.shape[:-1], np.inf)
        which = np.full(points.shape[:-1], -1)
        for k, (i, j) in enumerate(self.shapes()):
            sd = round_cone_distance(points, centres[:, None, i], centres[:, None, j], self.spheres[i].radius,
                                     self.spheres[j].radius)
            closer = sd < best
            best, which = np.where(closer, sd, best), np.where(closer, k, which)
        return best, which


def write(path, shapes, body_sha256):
    if len(shapes.spheres) > SHAPES_MAX or len(shapes.cones) > SHAPES_MAX:
        raise ValueError(f"{len(shapes.spheres)} spheres, {len(shapes.cones)} cones: the runtime takes {SHAPES_MAX} each")
    bad = [s.name for s in shapes.spheres
           if not (np.all(np.isfinite(s.center)) and math.isfinite(s.radius) and s.radius >= 0)]
    if bad:
        raise ValueError(f"spheres {bad}: a centre or radius is not finite, or a radius is negative")
    doc = {"schema": SCHEMA, "body_sha256": body_sha256,
           "spheres": [{"name": s.name, "bone": s.bone, "center": [float(v) for v in s.center],
                        "radius": float(s.radius)} for s in shapes.spheres],
           "cones": [[int(a), int(b)] for a, b in shapes.cones]}
    Path(path).write_text(json.dumps(doc, indent=1, allow_nan=False) + "\n", encoding="utf-8")
    return doc


def read(path):
    doc = json.loads(Path(path).read_text(encoding="utf-8"))
    if doc.get("schema") != SCHEMA:
        raise ValueError(f"{path}: not {SCHEMA}")
    spheres = [Sphere(s["name"], s["bone"], np.asarray(s["center"], float), float(s["radius"])) for s in doc["spheres"]]
    cones = [tuple(c) for c in doc["cones"]]
    if any(not (0 <= a < len(spheres) and 0 <= b < len(spheres) and a != b) for a, b in cones):
        raise ValueError(f"{path}: a cone must join two different spheres")
    return ColliderSet(spheres, cones, [{"body_sha256": doc["body_sha256"]}])


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def vertex_areas(points, faces):
    points, faces = np.asarray(points, float), np.asarray(faces, np.int64)
    area = 0.5 * np.linalg.norm(np.cross(points[faces[:, 1]] - points[faces[:, 0]], points[faces[:, 2]] - points[faces[:, 0]]), axis=1)
    out = np.zeros(len(points))
    for col in faces.T:
        np.add.at(out, col, area / 3)
    return out


def _segment_distance(points, a, b):
    ab = b - a
    t = np.clip((points - a) @ ab / max(ab @ ab, 1e-12), 0, 1)
    return np.linalg.norm(points - (a + t[:, None] * ab), axis=1)


def belonging(body, rig, segments):
    weights = np.asarray(body.weights, float)
    dominant = np.where(weights.max(1) > 0, weights.argmax(1), -1)
    out = np.full(len(body.points), -1)
    by_joint = {}
    for k, s in enumerate(segments):
        by_joint.setdefault(rig.index(s.joints[0]), []).append(k)
    for joint, ks in by_joint.items():
        mine = np.flatnonzero(dominant == joint)
        if not len(mine):
            continue
        near = np.stack([_segment_distance(body.points[mine], rig.position(segments[k].joints[0]),
                                           rig.position(segments[k].joints[1])) for k in ks])
        out[mine] = np.asarray(ks)[near.argmin(0)]
    return out


@dataclass
class Cone:
    a: np.ndarray
    b: np.ndarray
    ra: float
    rb: float

    def cut(self, ca, cb):
        d, dr = self.b - self.a, self.rb - self.ra
        return Cone(self.a + ca * d, self.b - cb * d, self.ra + ca * dr, self.rb - cb * dr)

    def distance(self, points):
        return round_cone_distance(points, self.a, self.b, self.ra, self.rb)


def _frame(u):
    e1 = np.cross(u, [0.0, 0.0, 1.0]) if abs(u[2]) < 0.9 else np.cross(u, [1.0, 0.0, 0.0])
    e1 /= np.linalg.norm(e1)
    return e1, np.cross(u, e1)


def _radii(tau, rho, length):
    zero = tau < 1e-9
    low = float(rho[zero].max(initial=0.0))
    below = tau < 1 - 1e-9
    high = max(low, float(np.max(rho[below] / (1 - tau[below]), initial=0.0)))
    high = max(low, min(high, math.sqrt(3) * float(rho.max(initial=0.0))))
    t, r = tau[~zero], rho[~zero]
    lo, hi = low, high
    for _ in range(4):
        ra = np.linspace(lo, hi, 33)
        rb = np.maximum(0.0, np.max((r[None] - (1 - t[None]) * ra[:, None]) / t[None], axis=1, initial=0.0))
        volume = math.pi * length * (ra * ra + ra * rb + rb * rb) / 3
        k = int(np.argmin(volume))
        lo, hi = ra[max(k - 1, 0)], ra[min(k + 1, len(ra) - 1)]
    return float(volume[k]), float(ra[k]), float(rb[k])


def cover(points, a, b):
    points = np.asarray(points, float)
    u = (b - a) / np.linalg.norm(b - a)
    e1, e2 = _frame(u)
    rel = points - a
    s = rel @ u
    side = np.stack([rel @ e1, rel @ e2], axis=1)
    t0, t1 = float(s.min()), float(s.max())
    length = max(t1 - t0, 1e-3)
    tau = (s - t0) / length

    def solve(o):
        return _radii(tau, np.linalg.norm(side - o, axis=1), length)

    best = minimize(lambda o: solve(o)[0], side.mean(0), method="Nelder-Mead",
                    options={"xatol": 1e-6, "fatol": 1e-14, "maxiter": 2000})
    _, ra, rb = solve(best.x)
    base = a + best.x[0] * e1 + best.x[1] * e2
    return Cone(base + t0 * u, base + t1 * u, ra, rb)


def radial_halves(points, cone, axis_index=-1, overlap=0.10):
    u = (cone.b - cone.a) / max(np.linalg.norm(cone.b - cone.a), 1e-12)
    rel = points - cone.a
    radial = rel - np.outer(rel @ u, u)
    radial -= radial.mean(0)
    _, vectors = np.linalg.eigh(radial.T @ radial)
    proj = radial @ vectors[:, axis_index]
    pad = overlap * float(proj.max() - proj.min())
    return proj >= -pad, proj <= pad


def axial_halves(points, cone, frac=0.5, overlap=0.10):
    u = (cone.b - cone.a) / max(np.linalg.norm(cone.b - cone.a), 1e-12)
    s = (points - cone.a) @ u
    lo, hi = float(s.min()), float(s.max())
    cut = lo + frac * (hi - lo)
    pad = overlap * (hi - lo)
    return s <= cut + pad, s >= cut - pad


def references(pieces, matrices):
    return np.concatenate([np.zeros((len(matrices), 0, 3))] + [M.skin_points(p.rest, p.weights, matrices)
                                                               for p in pieces], axis=1)


def g4_failing(body, pieces, clips, clip_pieces=None):
    out = []
    for name, _, matrices in clips:
        active = clip_pieces[name] if clip_pieces and name in clip_pieces else pieces
        refs = references(active, matrices)
        skin = M.skin_points(body.points, body.weights, matrices)
        fail = np.zeros(refs.shape[:2], bool)
        for f in range(len(matrices) if refs.shape[1] else 0):
            with H.MeshBvh(skin[f], body.faces) as bvh:
                start = 0
                for p in active:
                    end = start + len(p.r)
                    fail[f, start:end] = bvh.reach_violation(refs[f, start:end], p.r, p.thickness) > B.RESOLUTION
                    start = end
        out.append(fail)
    return out


class Reach:
    def __init__(self, rig, pieces, clips, g4, clip_pieces=None, extra=None):
        self.rig = rig
        self.matrices = np.concatenate([m for _, _, m in clips])
        refs_list, allow_list = [], []
        for n, _, m in clips:
            active = clip_pieces[n] if clip_pieces and n in clip_pieces else pieces
            refs_list.append(references(active, m))
            a_clip = np.concatenate([np.zeros(0)] + [p.r - p.thickness for p in active]) - RESOLUTION_M
            allow_list.append(np.broadcast_to(a_clip, (len(m), len(a_clip))))
        refs = np.concatenate(refs_list)
        allowance = np.concatenate(allow_list)
        keep = ~np.concatenate(g4)
        self.frame = np.broadcast_to(np.arange(len(self.matrices))[:, None], keep.shape)[keep]
        self.refs = refs[keep]
        self.allowance = allowance[keep]
        if extra is not None and len(extra[0]):
            ef, ep, em = extra
            self.frame = np.concatenate([self.frame, np.asarray(ef, np.int64)])
            self.refs = np.concatenate([self.refs, np.asarray(ep, float)])
            self.allowance = np.concatenate([self.allowance, np.asarray(em, float) - RESOLUTION_M])
        self._cache = {}

    def seen_from(self, joint):
        if joint not in self._cache:
            inverse = np.linalg.inv(self.matrices[:, self.rig.index(joint)])[self.frame]
            q = np.einsum("nab,nb->na", inverse[:, :3, :3], self.refs) + inverse[:, :3, 3]
            self._cache = {joint: (q, self.allowance)}
        return self._cache[joint]


def _failing(cone, q, m):
    return cone.distance(q) + m < 0


def _outside(cones, points, area):
    if not cones:
        return float(np.inf)
    return float(np.sum(area * np.maximum(np.min([c.distance(points) for c in cones], axis=0), 0.0)))


def _give_way_axis(cone, q, m, points, area):
    bad = _failing(cone, q, m)
    if not bad.any():
        return cone
    length = float(np.linalg.norm(cone.b - cone.a))
    u = (cone.b - cone.a) / length
    rel = q[bad] - cone.a
    y = rel @ u
    x = np.linalg.norm(rel - np.outer(y, u), axis=1)
    mb = m[bad]
    order = np.lexsort((x + mb, np.round(y / 5e-4)))
    first = np.r_[True, np.diff(np.round(y[order] / 5e-4)) != 0]
    near = order[first]
    rel_skin = np.asarray(points, float) - cone.a
    y_skin = rel_skin @ u
    x_skin = np.linalg.norm(rel_skin - np.outer(y_skin, u), axis=1)
    params = H.give_way(y[near], x[near], mb[near], y_skin, x_skin, area, length, cone.ra, cone.rb, CUTS, STEPS)
    if params is None:
        return None
    ca, cb, ra, rb = params
    part = cone.cut(ca, cb)
    found, a0, l0 = Cone(part.a, part.b, ra, rb), ca * length, (1 - ca - cb) * length
    scale = 1.0
    while np.any(profile_distance(y - a0, x, l0, found.ra * scale, found.rb * scale) + mb < 0):
        scale *= 0.98
        if scale < 1e-3:
            return None
    ra, rb = found.ra * scale, found.rb * scale
    if max(ra, rb) < 1e-3:
        return None
    return Cone(found.a, found.b, ra, rb)


def _cull_near(cone, q, m, max_shift):
    if not len(q):
        return q, m
    pad = max(cone.ra, cone.rb) + 2.0 * max_shift + float(np.maximum(-m, 0.0).max(initial=0.0)) + 1e-3
    lo = np.minimum(cone.a, cone.b) - pad
    hi = np.maximum(cone.a, cone.b) + pad
    keep = np.all((q >= lo) & (q <= hi), axis=1)
    return q[keep], m[keep]


def _give_way(cone, q, m, points, area):
    max_shift = 0.024
    qn, mn = _cull_near(cone, q, m, max_shift)
    base = _give_way_axis(cone, qn, mn, points, area)
    if base is not None and not _failing(cone, qn, mn).any():
        return base
    best = base
    best_out = _outside([base], points, area) if base is not None else float(np.inf)
    if base is not None and best_out <= 1e-12:
        return base
    length = float(np.linalg.norm(cone.b - cone.a))
    u = (cone.b - cone.a) / max(length, 1e-12)
    dirs = []
    bad = _failing(cone, qn, mn)
    if bad.any():
        rel_b = qn[bad] - cone.a
        rad_b = rel_b - np.outer(rel_b @ u, u)
        viol = -(cone.distance(qn[bad]) + mn[bad])
        w_dir = (rad_b * viol[:, None]).sum(axis=0)
        wn = float(np.linalg.norm(w_dir))
        if wn > 1e-9:
            dirs.append(-w_dir / wn)
    if base is not None:
        out_d = np.maximum(base.distance(points), 0.0)
        if out_d.any():
            rel_s = points - base.a
            rad_s = rel_s - np.outer(rel_s @ u, u)
            s_dir = (rad_s * (area * out_d)[:, None]).sum(axis=0)
            sn = float(np.linalg.norm(s_dir))
            if sn > 1e-9:
                dirs.append(s_dir / sn)
    for d in dirs:
        for step in (0.010, max_shift):
            if step >= min(cone.ra, cone.rb):
                continue
            shift = step * d
            a_s, b_s = cone.a + shift, cone.b + shift
            ra_s = max(0.0, cone.ra - step)
            rb_s = max(0.0, cone.rb - step)
            cand = _give_way_axis(Cone(a_s, b_s, ra_s, rb_s), qn, mn, points, area)
            if cand is None:
                continue
            cand_out = _outside([cand], points, area)
            if cand_out < best_out - 1e-12:
                best, best_out = cand, cand_out
    return best


def _p90_outside(cones, points):
    if not cones:
        return float(np.inf)
    return float(np.percentile(np.maximum(np.min([c.distance(points) for c in cones], axis=0), 0.0), 90))


def _max_outside(cones, points):
    if not cones:
        return float(np.inf)
    return float(np.maximum(np.min([c.distance(points) for c in cones], axis=0), 0.0).max())


def _fit_region(points, weight, ja, jb, q, m, thickness, depth, budget):
    whole = cover(points, ja, jb)
    if not _failing(whole, q, m).any():
        return [whole], "cover"
    single = [c for c in [_give_way(whole, q, m, points, weight)] if c is not None]
    best, mode = single, "given way"
    best_out = _outside(single, points, weight)
    best_p90 = _p90_outside(single, points)
    best_max = _max_outside(single, points)
    total_w = float(weight.sum())
    p90_lim = min(2.5 * thickness, 0.005)
    max_lim = min(3.0 * thickness, 0.010)
    avg_lim = min(thickness, 0.002)
    if depth <= 0 or budget < 2 or len(points) < 4 or (
            best_p90 <= p90_lim and best_max <= max_lim and best_out / total_w <= avg_lim):
        return best, mode
    candidates = [("axial", axial_halves(points, whole, frac, overlap=0.05)) for frac in (0.20, 0.35, 0.50, 0.65, 0.80)]
    candidates += [("split", radial_halves(points, whole, -1)), ("split", radial_halves(points, whole, -2))]
    min_half_max = 0.20 * min(whole.ra, whole.rb)
    min_half_end = 0.10 * min(whole.ra, whole.rb)
    for split_name, masks in candidates:
        if masks[0].sum() < 2 or masks[1].sum() < 2 or np.array_equal(masks[0], masks[1]):
            continue
        halves_fit = []
        for h in masks:
            hp, hw = points[h], weight[h]
            hc = _give_way(cover(hp, ja, jb), q, m, hp, hw)
            if hc is not None and (max(hc.ra, hc.rb) < min_half_max or min(hc.ra, hc.rb) < min_half_end):
                hc = None
            halves_fit.append((hp, hw, hc))
        pair = [hc for _, _, hc in halves_fit if hc is not None]
        if len(pair) < 2:
            continue
        if depth >= 2 and len(pair) + 1 <= budget:
            refined = []
            extra = budget - len(pair)
            for hp, hw, hc in halves_fit:
                if hc is not None and extra > 0 and len(hp) >= 4 and (
                        _p90_outside([hc], hp) > min(2.0 * thickness, 0.010) or _max_outside([hc], hp) > max_lim):
                    sub_w = cover(hp, ja, jb)
                    sub_masks = axial_halves(hp, sub_w) if split_name == "split" else radial_halves(hp, sub_w, -1)
                    if sub_masks[0].sum() >= 2 and sub_masks[1].sum() >= 2 and not np.array_equal(sub_masks[0], sub_masks[1]):
                        sub = [c for hm in sub_masks
                               for c in [_give_way(cover(hp[hm], ja, jb), q, m, hp[hm], hw[hm])]
                               if c is not None and max(c.ra, c.rb) >= min_half_max and min(c.ra, c.rb) >= min_half_end]
                        if len(sub) == 2 and _outside(sub, hp, hw) < _outside([hc], hp, hw) and (
                                (_outside([hc], hp, hw) - _outside(sub, hp, hw)) / float(hw.sum()) > 0.5 * avg_lim
                                or _p90_outside([hc], hp) - _p90_outside(sub, hp) > avg_lim
                                or _max_outside([hc], hp) - _max_outside(sub, hp) > 1.25 * avg_lim):
                            refined.extend(sub)
                            extra -= max(0, len(sub) - 1)
                            continue
                if hc is not None:
                    refined.append(hc)
            pair = refined
        po = _outside(pair, points, weight)
        pp90 = _p90_outside(pair, points)
        pmax = _max_outside(pair, points)
        avg_gain = (best_out - po) / total_w
        radial_pen = 0.5 * avg_lim if (mode == "axial" and split_name == "split") else 0.0
        if po < best_out and (
                avg_gain > avg_lim + radial_pen
                or (best_p90 > p90_lim and best_p90 - pp90 > avg_lim + radial_pen)
                or (best_max > max_lim and best_max - pmax > 1.25 * avg_lim + radial_pen)):
            best, mode, best_out, best_p90, best_max = pair, split_name, po, pp90, pmax
    return best, mode


def fit(body, rig, segments, pieces, clips, g4=None, clip_pieces=None, extra=None):
    for seg in segments:
        a, b = (rig.position(j) for j in seg.joints)
        if not np.linalg.norm(b - a) > 1e-9:
            raise ValueError(f"segment {seg.name!r}: joints {seg.joints[0]} and {seg.joints[1]} share a rest position")
    owner = belonging(body, rig, segments)
    area = vertex_areas(body.points, body.faces)
    g4 = g4_failing(body, pieces, clips, clip_pieces) if g4 is None else g4
    reach = Reach(rig, pieces, clips, g4, clip_pieces, extra=extra)
    thickness = min((p.thickness for p in pieces), default=0.0)
    spheres, cones = [], []
    log = [dict(g4_failing={name: int(f.sum()) for (name, _, _), f in zip(clips, g4) if f.any()})]
    seg_state = []
    for k, seg in enumerate(segments):
        mine = owner == k
        started = time.time()
        entry = dict(segment=seg.name, joint=seg.joints[0], vertices=int(mine.sum()), area_m2=round(float(area[mine].sum()), 5))
        log.append(entry)
        if mine.sum() < 2:
            entry["decision"] = "no skin"
            seg_state.append(None)
            continue
        points, weight = body.points[mine], area[mine]
        ja, jb = rig.position(seg.joints[0]), rig.position(seg.joints[1])
        whole = cover(points, ja, jb)
        entry["cover"] = dict(ra_mm=round(whole.ra * 1000, 1), rb_mm=round(whole.rb * 1000, 1),
                              length_mm=round(float(np.linalg.norm(whole.b - whole.a)) * 1000, 1),
                              uncovered=int(np.sum(whole.distance(points) > 1e-9)))
        q, m = reach.seen_from(seg.joints[0])
        qn, mn = _cull_near(whole, q, m, 0.024)
        held = _failing(whole, qn, mn)
        entry["held_points"] = int(held.sum())
        chosen, mode = _fit_region(points, weight, ja, jb, qn, mn, thickness, depth=0, budget=1)
        seg_state.append(dict(seg=seg, entry=entry, started=started, points=points, weight=weight,
                              ja=ja, jb=jb, whole=whole, qn=qn, mn=mn, chosen=chosen, mode=mode,
                              max_out=_max_outside(chosen, points)))
    used_cones = sum(len(st["chosen"]) for st in seg_state if st is not None)
    spare = max(0, SHAPES_MAX // 2 - used_cones)
    candidates = [st for st in seg_state if st is not None and st["mode"] != "cover" and len(st["points"]) >= 4]
    candidates.sort(key=lambda st: st["max_out"], reverse=True)
    for st in candidates:
        if spare <= 0:
            break
        base_n = len(st["chosen"])
        budget = min(2, base_n + spare)
        if budget < 2:
            continue
        chosen, mode = _fit_region(st["points"], st["weight"], st["ja"], st["jb"], st["qn"], st["mn"],
                                   thickness, depth=1, budget=budget)
        if len(chosen) > base_n:
            spare -= len(chosen) - base_n
            st["chosen"], st["mode"] = chosen, mode
    for st in seg_state:
        if st is None:
            continue
        seg, entry, whole, chosen, mode = st["seg"], st["entry"], st["whole"], st["chosen"], st["mode"]
        points, weight = st["points"], st["weight"]
        if mode == "cover":
            entry["decision"] = "cover"
        else:
            entry["decision"] = mode + (
                "" if not chosen else f", length kept {np.mean([np.linalg.norm(c.b - c.a) for c in chosen]) / np.linalg.norm(whole.b - whole.a):.2f}")
        entry["radii_mm"] = [[round(c.ra * 1000, 1), round(c.rb * 1000, 1)] for c in chosen]
        outside = np.min([c.distance(points) for c in chosen], axis=0) if chosen else np.full(len(points), np.inf)
        entry["skin_outside"] = dict(share=round(float(weight[outside > 1e-9].sum() / weight.sum()), 3),
                                     depth_p90_mm=round(float(np.percentile(np.maximum(outside, 0), 90)) * 1000, 1))
        for n, c in enumerate(chosen):
            stem = seg.name if len(chosen) == 1 else f"{seg.name}/{n + 1}"
            spheres += [Sphere(f"{stem}.a", seg.joints[0], c.a, c.ra), Sphere(f"{stem}.b", seg.joints[0], c.b, c.rb)]
            cones.append((len(spheres) - 2, len(spheres) - 1))
        entry["shapes"] = len(chosen)
        entry["seconds"] = round(time.time() - st["started"], 1)
    return ColliderSet(spheres, cones, log)


def reach_need(shapes, rig, rest, weights, thickness, matrices, margin=1e-4):
    """Minimum r (m) per vertex so a piece's reference clears `shapes` + `thickness` across `matrices`."""
    if not shapes.spheres or not len(matrices):
        return np.zeros(len(rest))
    ref = M.skin_points(rest, weights, matrices)
    centres = shapes.posed(rig, matrices)
    sd, _ = shapes.distance(ref, centres)
    return np.maximum(0.0, float(thickness) - sd + float(margin)).max(axis=0)


def g7(shapes, rig, pieces, clips, g4=None):
    """Count vertices whose reference is held deeper than r inside the fitted shapes."""
    out = {p.id: dict(clips={}, held=set()) for p in pieces}
    starts = np.cumsum([0] + [len(p.r) for p in pieces])
    if g4 is not None:
        for k, p in enumerate(pieces):
            failing = np.concatenate([f[:, starts[k]:starts[k + 1]] for f in g4]).any(0)
            out[p.id]["g4_vertices"] = int(failing.sum())
    if not shapes.spheres:
        return {k: dict({n: x for n, x in v.items() if n != "held"}, clips={}, held_vertices=0, worst_mm=0.0)
                for k, v in out.items()}
    for c, (name, _, matrices) in enumerate(clips):
        centres = shapes.posed(rig, matrices)
        for k, p in enumerate(pieces):
            ref = M.skin_points(p.rest, p.weights, matrices)
            sd, _ = shapes.distance(ref, centres)
            violation = p.thickness - sd - p.r
            bad = violation > 0
            if g4 is not None:
                bad &= ~g4[c][:, starts[k]:starts[k + 1]]
                violation = np.where(bad, violation, 0.0)
            if bad.any():
                vertices = np.flatnonzero(bad.any(0))
                out[p.id]["held"] |= set(vertices.tolist())
                out[p.id]["clips"][name] = dict(worst_mm=round(float(violation.max()) * 1000, 1),
                                                frames=int(bad.any(1).sum()), vertices=len(vertices))
    return {k: dict({n: x for n, x in v.items() if n != "held"}, held_vertices=len(v["held"]),
                    worst_mm=max([c["worst_mm"] for c in v["clips"].values()], default=0.0)) for k, v in out.items()}


def surface_points(shapes, centres, rings=24, around=32):
    points, owner = [], []
    for k, (i, j) in enumerate(shapes.shapes()):
        a, b = centres[i], centres[j]
        ra, rb = shapes.spheres[i].radius, shapes.spheres[j].radius
        d = b - a
        length = np.linalg.norm(d)
        u = d / length if length > 1e-9 else np.array([0.0, 1.0, 0.0])
        e1, e2 = _frame(u)
        angle = np.linspace(0, 2 * np.pi, around, endpoint=False)
        ring = np.outer(np.cos(angle), e1) + np.outer(np.sin(angle), e2)
        for t in np.linspace(0, 1, rings) if length > 1e-9 else []:
            points.append(a + t * d + (ra + t * (rb - ra)) * ring)
            owner += [k] * around
        for centre, radius, sign in ((a, ra, -1), (b, rb, 1)):
            for lat in np.linspace(0.15, 1, 6) * (np.pi / 2):
                points.append(centre + radius * (np.cos(lat) * ring + sign * np.sin(lat) * u))
                owner += [k] * around
    if not points:
        return np.zeros((0, 3)), np.zeros(0, int)
    points, owner = np.concatenate(points), np.asarray(owner)
    keep = np.ones(len(points), bool)
    for k, (i, j) in enumerate(shapes.shapes()):
        sd = round_cone_distance(points, centres[i], centres[j], shapes.spheres[i].radius, shapes.spheres[j].radius)
        keep &= (owner == k) | (sd > 1e-6)
    return points[keep], owner[keep]


def proud(shapes, body):
    """How far fitted shapes stand proud of the skin at rest (mm): {all: [p50, p90, max], segments: {...}}."""
    if not shapes.spheres:
        return dict(all=None, segments={})
    points, owner = surface_points(shapes, np.stack([s.center for s in shapes.spheres]))
    _, _, distance, closest, normal = body.closest(points)
    outside = np.einsum("nj,nj->n", points - closest, normal) > 0
    mm = np.where(outside, distance, 0.0) * 1000
    stats = lambda v: [round(float(np.percentile(v, q)), 1) for q in (50, 90)] + [round(float(v.max()), 1)] if len(v) else None
    names = [shapes.segment(s) for s in shapes.shapes()]
    segments = {name: stats(mm[np.isin(owner, [k for k, n in enumerate(names) if n == name])])
                for name in dict.fromkeys(names)}
    return dict(all=stats(mm), segments=segments)


def main(argv=None):
    """CLI: fit body shapes for an outfit script and write <out.json>."""
    from . import cook as CK
    from . import verify as V
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) != 3:
        raise SystemExit("usage: python -m garment.colliders <outfit.py> <segments.json> <out.json>")
    script, segments_path, out = (Path(a) for a in argv)
    with tempfile.TemporaryDirectory() as scratch:
        prev = {k: os.environ.get(k) for k in ("GARMENT_SIDECAR_DIR", "GARMENT_CORRECTIVES")}
        os.environ["GARMENT_SIDECAR_DIR"] = scratch
        os.environ["GARMENT_CORRECTIVES"] = "0"
        try:
            ns = runpy.run_path(str(script.resolve()), run_name="__main__")
        finally:
            for k, v in prev.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v
        outfit = ns.get("o")
        written = sorted(Path(scratch).glob("*.cloth.glb"))
        if outfit is None or len(written) != 1:
            raise SystemExit(f"{script}: expected script to define Outfit `o` and write one .cloth.glb")
        data = written[0].read_bytes()
    sc = CK.read_sidecar(data)
    rig = Rig.from_glb(outfit.model.glb)
    by_id = {p.id: p for p in sc.pieces}
    r_ceil = {p.id: np.full(len(p.points), 0.25, float) for p in sc.pieces}
    for outer_id, inner_id in sc.layers:
        if outer_id in by_id and inner_id in by_id:
            outer_p, inner_p = by_id[outer_id], by_id[inner_id]
            ceil = r_ceil[inner_id]
            r_in = inner_p.r.astype(float)
            t_in = M.ray_hits(inner_p.points.astype(float), -inner_p.b.astype(float),
                              outer_p.points.astype(float), outer_p.faces)[0]
            direct = np.isfinite(t_in)
            ceil[direct] = np.minimum(ceil[direct], r_in[direct])
            t_hit, face, bary = B.layer_hits(outer_p, inner_p, outfit.body.points, outfit.body.faces)
            t_sum = float(outfit.fabrics[outer_p.fabric]["thickness"] + outfit.fabrics[inner_p.fabric]["thickness"])
            reach_o = np.minimum(outer_p.d.astype(float), outer_p.r.astype(float))
            for v in np.flatnonzero(np.isfinite(t_hit) & (face >= 0)):
                corners = inner_p.faces[face[v]]
                bw = bary[v]
                budget = max(float(t_hit[v] - t_sum - reach_o[v]), 0.0)
                total_r = float(np.dot(bw, r_in[corners]))
                for c, w in zip(corners, bw):
                    if w >= 0.25:
                        ceil[c] = min(ceil[c], float(r_in[c]))
                    elif w > 1e-12 and r_in[c] > 0.0:
                        headroom = max(0.0, (budget - (total_r - float(w) * float(r_in[c]))) / float(w))
                        ceil[c] = min(ceil[c], headroom)
    pieces, raw_pieces = [], []
    for p, authored in zip(sc.pieces, outfit.pieces):
        w = np.zeros((len(p.points), len(rig.joints)))
        np.add.at(w, (np.arange(len(w))[:, None], p.joints.astype(int)), p.weights.astype(float))
        r_raw = p.r.astype(float)
        r_fit = np.where(r_raw > 0.0, np.maximum(r_raw, r_ceil[p.id]), r_raw)
        raw_pieces.append(Piece(p.id, p.points.astype(float), p.faces, r_raw, w, authored.thickness))
        pieces.append(Piece(p.id, p.points.astype(float), p.faces, r_fit, w, authored.thickness))
    clip_pieces = {}
    seats = outfit.seat_planes()
    for cname in seats:
        clip_pieces[cname] = list(raw_pieces)
    committed_path = outfit.sidecar_path()
    if committed_path.is_file() and outfit.clips is not None:
        committed = CK.read_sidecar(committed_path.read_bytes())
        by_clip = V.clip_correctives(committed, outfit.clips, outfit.shown)
        c_by_id = {p.id: p for p in committed.pieces}
        if by_clip and all(p.id in c_by_id and len(c_by_id[p.id].points) == len(p.rest) for p in raw_pieces):
            for clip_name, corr_name in by_clip.items():
                clip_pieces[clip_name] = [
                    Piece(p.id, p.rest + c_by_id[p.id].correctives[corr_name][0].astype(float),
                          p.faces, p.r, p.weights, p.thickness)
                    for p in raw_pieces
                ]
    clips = clip_poses(outfit.model.glb, rig.joints, list(outfit.clip_paths().items()))
    extra = None
    if seats:
        seat_gap_v = B.seat_gap(outfit.body, sc, {p.id: outfit.fabrics[p.fabric] for p in sc.pieces})
        covered_body = np.isfinite(seat_gap_v)
        if np.any(covered_body):
            ef, ep, em = [], [], []
            frame_offset = 0
            for cname, _, matrices in clips:
                if cname in seats:
                    cv = seats[cname]
                    norms = np.maximum(np.linalg.norm(cv[:, :3], axis=1), 1e-12)
                    n_unit = cv[:, :3] / norms[:, None]
                    d_unit = cv[:, 3] / norms
                    skin_c = M.skin_points(outfit.body.points[covered_body], outfit.body.weights[covered_body], matrices)
                    gaps_c = seat_gap_v[covered_body]
                    for fi in range(len(matrices)):
                        pts = skin_c[fi]
                        sd_planes = pts @ n_unit.T + d_unit[None, :]
                        face_idx = np.argmax(sd_planes, axis=1)
                        d_cv = sd_planes[np.arange(len(pts)), face_idx]
                        is_top = n_unit[face_idx, 1] > 0.7
                        near = is_top & (d_cv >= -0.01) & (d_cv <= 0.06)
                        if np.any(near):
                            proj = pts[near] - d_cv[near, None] * n_unit[face_idx[near]]
                            ef.append(np.full(len(proj), frame_offset + fi, np.int64))
                            ep.append(proj)
                            em.append(-gaps_c[near])
                frame_offset += len(matrices)
            if ef:
                extra = (np.concatenate(ef), np.concatenate(ep), np.concatenate(em))
    segments = segments_from(json.loads(segments_path.read_text(encoding="utf-8")))
    g4 = g4_failing(outfit.body, pieces, clips, clip_pieces or None)
    shapes = fit(outfit.body, rig, segments, pieces, clips, g4, clip_pieces or None, extra=extra)
    write(out, shapes, sha256(outfit.body_path))
    print(f"{out}: {len(shapes.spheres)} spheres, {len(shapes.cones)} cones on {outfit.body_path.name}")


if __name__ == "__main__":
    main()
