"""Authoring of one outfit's cloth: `Outfit` and `Piece` on a render model and closed body.

An outfit script authors the sim mesh, pins, `r`, and skin weights, then declares layer/separation rules and
correctives. `Outfit.resolve()` resolves them in one fixed dependency order and `Outfit.write()` writes the minimal
`.cloth.glb` sidecar (meshes, maps, layers, baked correctives — zero receipts or provenance metadata).
"""
import copy
import hashlib
import json
import os
from pathlib import Path

import numpy as np
from scipy.spatial import cKDTree

from garment_blob import single
from . import body as B
from . import cook as CK
from . import host as H
from . import mesh as M

INFLUENCES = 4
MAX_DISTANCE_MAX = 1.0
SEPARATE_RESOLUTION = B.RESOLUTION


def top_influences(weights, count=INFLUENCES):
    """Top `count` weights per row, renormalized; ties keep lower joint first, empty lanes repeat the strongest."""
    weights = np.asarray(weights, float)
    if weights.shape[1] < count:
        weights = np.pad(weights, ((0, 0), (0, count - weights.shape[1])))
    order = np.argsort(-weights, axis=1, kind="stable")[:, :count]
    values = np.take_along_axis(weights, order, axis=1)
    values /= np.maximum(values.sum(1, keepdims=True), 1e-30)
    order = np.where(values == 0, order[:, :1], order)
    return order, values


class Fields:
    """Per-vertex fields for building boolean masks over a Piece."""

    def __init__(self, piece):
        self._p = piece

    x = property(lambda s: s._p.x[:, 0])
    y = property(lambda s: s._p.x[:, 1])
    z = property(lambda s: s._p.x[:, 2])
    r = property(lambda s: s._p.r)
    all = property(lambda s: np.ones(len(s._p.x), bool))
    boundary = property(lambda s: M.boundary(s._p.faces, len(s._p.x)))

    @property
    def geo(self):
        return M.geodesic(self._p.x, self._p.faces, self._p.pins)

    @property
    def seam(self):
        render = self._p.render
        sewn = np.unique(render.region)
        sewn = sewn[~render.labelled[sewn]]
        if not len(sewn):
            return np.full(len(self._p.x), np.inf)
        return cKDTree(render.positions[sewn]).query(self._p.x)[0]

    @property
    def gap(self):
        return self._p.outfit.body.closest(self._p.x)[2]

    @property
    def w(self):
        return _Columns(self._p)

    @property
    def dominant(self):
        names = np.array([j.split(":")[-1] for j in self._p.joints])
        return names[np.argmax(self._p.w, axis=1)]

    def sector(self, start_deg, end_deg, center_xz=(0.0, 0.0)):
        x, z = self._p.x[:, 0] - center_xz[0], self._p.x[:, 2] - center_xz[1]
        a = np.degrees(np.arctan2(x, z)) % 360
        start, end = start_deg % 360, end_deg % 360
        return (a >= start) & (a < end) if start <= end else (a >= start) | (a < end)


class _Columns:
    def __init__(self, piece):
        self._p = piece

    def __getitem__(self, name):
        return self._p.w[:, self._p.joint(name)]


class Piece:
    """One cloth sim mesh with its maps (r, d, R, b) and dense skin weights."""

    def __init__(self, outfit, piece_id, label, fabric, thickness, joints):
        self.outfit, self.id, self.label, self.fabric = outfit, piece_id, int(label), fabric
        self.thickness, self.joints = float(thickness), list(joints)
        self.render = None
        self.f = Fields(self)
        self.correctives = {}
        self.x = np.zeros((0, 3))
        self.faces = np.zeros((0, 3), np.int64)
        self._fresh()

    def _fresh(self):
        n = len(self.x)
        self.r, self.d, self.R = (np.full(n, np.nan) for _ in range(3))
        self.b = np.full((n, 3), np.nan)
        self.w = np.zeros((n, len(self.joints)))
        self.overrides = []

    def _mask(self, mask):
        mask = self.f.all if mask is None else np.asarray(mask)
        if mask.dtype != bool or mask.shape != (len(self.x),):
            raise ValueError(f"{self.id}: a mask is a boolean array over the {len(self.x)} sim vertices")
        return mask

    def joint(self, name):
        for j, full in enumerate(self.joints):
            if name in (full, full.split(":")[-1]):
                return j
        raise KeyError(f"{self.id}: no joint {name!r} in the model's skin")

    @property
    def pins(self):
        return self.r == 0

    # Sim mesh ----------------------------------------------------------------
    def create(self, source, vertices, outer=None):
        self.render = self.outfit.model.piece(self.label, source, outer)
        points, faces, _ = M.simplify(self.render.sheet_points, self.render.sheet_faces, vertices)
        self.x, self.faces = np.asarray(points, float), np.asarray(faces, np.int64)
        self._fresh()

    def set_mesh(self, points, faces):
        self.x, self.faces = np.asarray(points, float).reshape(-1, 3), np.asarray(faces, np.int64).reshape(-1, 3)
        self._fresh()

    def offset(self, mask, mm, along=None):
        """Move masked vertices along their normals or a 3-vector / per-vertex unit vectors by mm."""
        mask = self._mask(mask)
        if along is None:
            self.x = M.offset(self.x, self.faces, mask, mm / 1000)
        else:
            direction = np.asarray(along, float)
            if direction.ndim == 1 and direction.shape == (3,):
                direction = np.broadcast_to(direction, self.x.shape)
            elif direction.shape != self.x.shape:
                raise ValueError(f"{self.id}: along must have shape {self.x.shape} or (3,), not {direction.shape}")
            distance = np.broadcast_to(np.asarray(mm, float) / 1000, (len(self.x),))
            self.x = self.x.copy()
            self.x[mask] += distance[mask, None] * direction[mask]

    def offset_away(self, mask, mm, lift_y=0.0):
        away = -B.directions(self.x, self.faces, self.outfit.body)
        if lift_y:
            away = away.copy()
            away[:, 1] += float(lift_y)
            away /= np.maximum(np.linalg.norm(away, axis=1, keepdims=True), 1e-12)
        self.offset(mask, mm, along=away)

    def nearest(self, points):
        return cKDTree(self.x).query(np.asarray(points, float).reshape(-1, 3))[1]

    def from_render(self, mask):
        face, bary, _ = M.closest(self.x, self.render.sheet_points, self.render.sheet_faces)
        corner = np.asarray(mask, bool)[self.render.sheet_render][self.render.sheet_faces[face]]
        return ~((bary * ~corner).sum(1) > 0)

    # Maps --------------------------------------------------------------------
    def pin(self, mask):
        self.r[self._mask(mask)] = 0

    def pin_bound(self, height):
        """Iteratively pin sim vertices carrying seam, split, or top-band render vertices."""
        model = self.outfit.model
        before = self.pins.copy()
        added = True
        while added:
            added = False
            for k, marks in enumerate(model.marks(self.label)):
                if marks is None:
                    continue
                must = marks["labelled"] & (marks["seam"] | marks["split"] | (marks["height"] <= height))
                binding = M.grow(model.positions[k], model.faces[k], marks["labelled"], single(self.x).astype(float),
                                 self.faces, self.pins)
                carried = self.faces[binding.triangle[must]][binding.bary[must] > 0]
                new = np.setdiff1d(carried, np.flatnonzero(self.pins))
                if len(new):
                    self.r[new] = 0
                    added = True
        return int((self.pins & ~before).sum())

    def unpin(self, mask):
        self.r[self._mask(mask) & self.pins] = np.nan

    def gradient(self, rate, cap, mask=None, start=0.0, base=0.0):
        mask = self._mask(mask) & ~self.pins
        if not self.pins.any():
            raise ValueError(f"{self.id}: pin the piece before its max-distance gradient")
        geo, _ = M.geodesic_depth(self.x, self.faces, np.flatnonzero(self.pins))
        mask &= geo >= start
        self.r[mask] = np.minimum(base + rate * (geo - start), cap)[mask]

    def hip_gradient(self, upper=(0.15, 0.03), hem_cap=0.10, hip_joints=("LeftUpLeg", "RightUpLeg")):
        """Two-stage max-distance gradient: tight above the hip line, linear to hem_cap below."""
        rate, cap = float(upper[0]), float(upper[1])
        self.gradient(rate=rate, cap=cap)
        hip = 0.5 * (self.outfit.joint_rest(hip_joints[0])[1] + self.outfit.joint_rest(hip_joints[1])[1])
        depth = self.f.geo
        band = np.abs(self.f.y - hip) < 0.015
        if not np.any(band):
            raise ValueError(f"{self.id}: no sim vertices within 15 mm of hip height {hip:.3f} m")
        start = float(np.median(depth[band]))
        if not (float(depth.max()) > start + 1e-9):
            raise ValueError(f"{self.id}: no vertices extend below hip depth {start:.3f} m")
        base = min(rate * start, cap)
        self.gradient(rate=(float(hem_cap) - base) / (float(depth.max()) - start), cap=float(hem_cap), start=start, base=base)

    def plane_backstop(self, mask):
        self.paint("d", mask, 0.0)
        self.paint("R", mask, np.inf)

    def paint(self, name, mask, value):
        mask = self._mask(mask)
        if name == "r":
            self.r[mask] = np.broadcast_to(np.asarray(value, float), self.r.shape)[mask]
            return
        if name not in ("d", "R"):
            raise ValueError(f"{self.id}: paint takes r, d or R, not {name!r}")
        value = np.broadcast_to(np.asarray(value, float), (len(self.x),)).copy()
        self.overrides.append(dict(name=name, kind="paint", mask=mask.copy(), value=value, iterations=0))

    def smooth(self, name, mask, iterations=1):
        mask = self._mask(mask)
        if name in ("d", "R"):
            self.overrides.append(dict(name=name, kind="smooth", mask=mask.copy(), value=None, iterations=int(iterations)))
            return
        if name != "r":
            raise ValueError(f"{self.id}: smooth takes r, d or R, not {name!r}")
        _smooth(self, self.r, mask & ~self.pins, iterations)

    # Weights -----------------------------------------------------------------
    def weights_from(self, surface, nearest=None):
        if surface.joints != self.joints:
            raise ValueError(f"{self.id}: the surface is skinned on other joints than the model")
        if nearest:
            distance, near = cKDTree(surface.points).query(self.x, k=min(nearest, len(surface.points)))
            distance, near = distance.reshape(len(self.x), -1), near.reshape(len(self.x), -1)
            inverse = 1 / np.maximum(distance, 1e-4) ** 2
            return np.einsum("nk,nkj->nj", inverse, surface.weights[near]) / inverse.sum(1, keepdims=True)
        query = self.x.copy()
        edge = M.boundary(self.faces, len(self.x))
        if edge.any():
            ring = M.neighbours(self.faces, len(self.x)).astype(float)
            mean = (ring @ self.x) / np.maximum(np.asarray(ring.sum(1)), 1)
            query[edge] += 0.25 * (mean[edge] - self.x[edge])
        face, bary, _ = M.closest(query, surface.points, surface.faces)
        return np.einsum("nk,nkj->nj", bary, surface.weights[surface.faces[face]])

    def weights_transfer(self, surface, mask=None, nearest=None):
        mask = self._mask(mask)
        self.w[mask] = self.weights_from(surface, nearest)[mask]

    def weights_set(self, mask, joint, weight):
        mask, j = self._mask(mask), self.joint(joint)
        others = self.w[mask].copy()
        others[:, j] = 0
        total = others.sum(1, keepdims=True)
        if weight < 1 and np.any(total == 0):
            raise ValueError(f"{self.id}: a masked vertex has no other joint to take the remaining weight")
        others *= (1 - weight) / np.maximum(total, 1e-30)
        others[:, j] = weight
        self.w[mask] = others

    def weights_blend(self, mask, a, b, by):
        mask = self._mask(mask)
        by = np.broadcast_to(np.asarray(by, float), (len(self.x),))[:, None]
        blended = (1 - by) * np.asarray(a, float) + by * np.asarray(b, float)
        self.w[mask] = (blended / np.maximum(blended.sum(1, keepdims=True), 1e-30))[mask]

    def weights_smooth(self, mask, iterations=1):
        mask = self._mask(mask)
        adjacency = M.neighbours(self.faces, len(self.x)).astype(float)
        count = np.maximum(np.asarray(adjacency.sum(1)), 1)
        for _ in range(iterations):
            self.w[mask] = (0.5 * self.w + 0.5 * (adjacency @ self.w) / count)[mask]

    def follow_body(self, facing_deg=46.0, jump=2.0, passes=3000, include_pins=False, under_fn=None, fold_joints=None):
        """Transfer body skin weights under directly facing cloth and harmonically fill bridged gaps."""
        body = self.outfit.body
        _, _, _, closest, normal = body.closest(self.x)
        under = np.einsum("ij,ij->i", M.vertex_normals(self.x, self.faces), normal) >= np.cos(np.radians(facing_deg))
        e = M.edges(self.faces)
        jump_mask = np.linalg.norm(closest[e[:, 0]] - closest[e[:, 1]], axis=1) > (
            jump * np.linalg.norm(self.x[e[:, 0]] - self.x[e[:, 1]], axis=1))
        under[e[jump_mask].ravel()] = False
        if under_fn is not None:
            under = self._mask(under_fn(self, under))
        bw = self.weights_from(M.Surface(body.points, body.faces, body.weights, body.joints))
        self.weights_blend(~self.pins, self.w, bw, 1.0)
        if include_pins:
            self.weights_blend(self.pins & under, self.w, bw, 1.0)
        if fold_joints:
            for target_name, sources in fold_joints.items():
                try:
                    tj = self.joint(target_name)
                except KeyError:
                    continue
                for src_name in sources:
                    try:
                        sj = self.joint(src_name)
                    except KeyError:
                        continue
                    if sj == tj:
                        continue
                    self.w[~self.pins, tj] += self.w[~self.pins, sj]
                    self.w[~self.pins, sj] = 0.0
        self.weights_smooth(~self.pins & ~under, iterations=passes)

    def built(self):
        problems = []
        for name in ("r", "d", "R"):
            bad = np.flatnonzero(np.isnan(getattr(self, name)))
            if len(bad):
                problems.append(f"{name} unset on {len(bad)} vertices (first {bad[:5].tolist()})")
        if np.isnan(self.b).any():
            problems.append("b unset")
        if np.any(self.r < 0) or np.any(self.r > MAX_DISTANCE_MAX) or np.any(self.d < 0) or np.any(self.R < 0):
            problems.append(f"r must lie in [0, {MAX_DISTANCE_MAX}] m, d and R must be non-negative")
        empty = np.flatnonzero(self.w.sum(1) <= 0)
        if len(empty):
            problems.append(f"no weights on {len(empty)} vertices (first {empty[:5].tolist()})")
        if problems:
            raise ValueError(f"{self.id}: " + "; ".join(problems))
        order, values = top_influences(self.w)
        return CK.Piece(id=self.id, label=self.label, fabric=self.fabric, points=single(self.x),
                        faces=self.faces.copy(), joints=order.astype("<u2"), weights=single(values),
                        r=single(self.r), d=single(self.d), R=single(self.R), b=single(self.b),
                        correctives={k: tuple(single(a) for a in shape) for k, shape in self.correctives.items()})


def _overrides(piece, d, R):
    for o in piece.overrides:
        target = {"d": d, "R": R}[o["name"]]
        if o["kind"] == "paint":
            target[o["mask"]] = o["value"][o["mask"]]
        else:
            _smooth(piece, target, o["mask"], o["iterations"])


def _smooth(piece, target, mask, iterations):
    adjacency = M.neighbours(piece.faces, len(piece.x)).astype(float)
    count = np.maximum(np.asarray(adjacency.sum(1)).ravel(), 1)
    for _ in range(iterations):
        target[mask] = 0.5 * target[mask] + 0.5 * (adjacency @ target / count)[mask]


def _stretch_r(q, e, excess, capped=None):
    fixed = q.pins if capped is None else (q.pins | capped)
    r = q.r.copy()
    a, b = e[:, 0], e[:, 1]
    while True:
        deficit = excess - r[a] - r[b]
        short = (deficit > 1e-6) & ~(fixed[a] & fixed[b])
        if not short.any():
            break
        share = np.where(fixed[a] | fixed[b], 1.0, 0.5)[short] * deficit[short]
        for end in (a, b):
            grow = ~fixed[end[short]]
            np.maximum.at(r, end[short][grow], r[end[short][grow]] + share[grow])
    return r


def layer_rays(outer, inner, reach, sign=1.0):
    t, f, b = np.full(len(outer.x), np.inf), np.full(len(outer.x), -1), np.zeros((len(outer.x), 3))
    for v in range(len(outer.x)):
        hit = M.ray_hits(outer.x[v:v + 1], sign * outer.b[v:v + 1], inner.x, inner.faces, reach[v])
        t[v], f[v], b[v] = hit[0][0], hit[1][0], hit[2][0]
    return t, f, b


def overlap(outer_x, outer_faces, outer_b, inner_x, inner_faces, inner_b, outer_reach=np.inf, inner_reach=np.inf):
    reach = np.broadcast_to(np.asarray(outer_reach, float), (len(outer_x),))
    g_out = np.array([M.ray_hits(x[None], b[None], inner_x, inner_faces, t)[0][0]
                      for x, b, t in zip(outer_x, outer_b, reach)])
    reach = np.broadcast_to(np.asarray(inner_reach, float), (len(inner_x),))
    g_in = np.array([M.ray_hits(x[None], -b[None], outer_x, outer_faces, t)[0][0]
                     for x, b, t in zip(inner_x, inner_b, reach)])
    return g_out, g_in


def load_body(model, body_path):
    """Load and prove a closed, outward-facing complete body GLB on the model's skeleton."""
    path = Path(body_path)
    source = M.RenderModel(path)
    if source.joints != model.joints or not np.array_equal(
            np.asarray(source.glb.inverse_binds(), np.float32), np.asarray(model.glb.inverse_binds(), np.float32)):
        raise ValueError(f"{path}: the body's joints or inverse binds differ from the model's")
    points, faces, weights, normals, offset = [], [], [], [], 0
    for k, prim in enumerate(source.primitives):
        x, f = source.positions[k], source.faces[k]
        points.append(x)
        faces.append(f + offset)
        weights.append(source.weights(k))
        if "NORMAL" in prim["attributes"]:
            n = source.glb.accessor(prim["attributes"]["NORMAL"])
        else:
            n = np.zeros_like(x)
            for col in f.T:
                np.add.at(n, col, np.cross(x[f[:, 1]] - x[f[:, 0]], x[f[:, 2]] - x[f[:, 0]]))
        normals.append(n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12))
        offset += len(x)
    pts, tri = np.concatenate(points), np.concatenate(faces)
    failures = B.prove(pts, tri)
    if failures:
        raise ValueError(f"{path}: not a proven closed body (" + "; ".join(failures) + ")")
    return B.Body(pts, tri, np.concatenate(normals), np.concatenate(weights), source.joints)


def _canonicalize_piece(p):
    """Permute piece vertices into canonical [kinematic (r == 0) | free (r > 0)] order in place."""
    order = np.concatenate([np.flatnonzero(p.pins), np.flatnonzero(~p.pins)])
    if np.array_equal(order, np.arange(len(order))):
        return
    inv = np.empty_like(order)
    inv[order] = np.arange(len(order))
    p.x = p.x[order]
    p.r = p.r[order]
    p.d = p.d[order]
    p.R = p.R[order]
    p.b = p.b[order]
    p.w = p.w[order]
    p.faces = inv[p.faces]
    if p.layer_d is not None:
        hit, values = p.layer_d
        # values was stored only for hit vertices; reconstruct dense array to permute cleanly.
        full = np.zeros(len(order), float)
        full[hit] = values
        hit_p = hit[order]
        p.layer_d = (hit_p, full[order][hit_p])
    p.overrides = [
        dict(ov, mask=ov["mask"][order], value=None if ov["value"] is None else ov["value"][order])
        for ov in p.overrides
    ]
    p.f = Fields(p)


class Outfit:
    """One outfit model, its closed body, and its authored cloth pieces."""

    def __init__(self, script, root, model, body, fabrics, colliders=None, clips=None, looks=(), seats=None,
                 seated=None, places=(), sidecar=None):
        self.root = Path(root).resolve()
        self.script = None if script is None else Path(script).resolve()
        self.model_path = self._resolve(model)
        self.model = M.RenderModel(self.model_path)
        self.fabrics = (fabrics if isinstance(fabrics, dict)
                        else json.loads(self._resolve(fabrics).read_text(encoding="utf-8"))["fabrics"])
        self.body_path = self._resolve(body)
        self.body = load_body(self.model, self.body_path)
        self.colliders = None if colliders is None else self._resolve(colliders)
        self.clips = None if clips is None else self._resolve(clips)
        self.seated = sorted(seated or [])
        if self.seated:
            known = set() if self.clips is None else M.seated(self.clips)
            if set(self.seated) - known:
                raise ValueError(f"outfit cleared for non-seated clips {sorted(set(self.seated) - known)}")
        if places and self.clips is None:
            raise ValueError("places name clips of a clip manifest; declare the outfit's clips")
        self.shown = [] if self.clips is None else M.gated(self.clips, self.seated, places)
        self.looks = [self._resolve(look) for look in looks]
        given = dict((seats() if callable(seats) else seats) or {})
        if self.clips is not None:
            hidden = M.seated(self.clips) - set(self.seated)
            given = {clip: s for clip, s in given.items() if clip not in hidden}
        self.seats = {clip: (s["planes"] if isinstance(s, dict) else s) for clip, s in given.items()}
        self._explicit_sidecar = None if sidecar is None else self._resolve(sidecar)
        self.pieces = []
        self.layers = []
        self.separations = []
        self.layer_rules = []
        self.corrective_requests = []
        self.corrective_records = {}
        self._resolved = None
        self._clip_matrices_cache = {}

    def _resolve(self, path):
        p = Path(path)
        return p.resolve() if p.is_absolute() else (self.root / p).resolve()

    def _committed_path(self):
        if self._explicit_sidecar is not None:
            return self._explicit_sidecar
        if self.script is not None:
            return self.script.with_suffix(".cloth.glb")
        return self.model_path.with_name(self.model_path.name.removesuffix(".glb") + ".cloth.glb")

    def sidecar_path(self):
        target = self._committed_path()
        folder = os.environ.get("GARMENT_SIDECAR_DIR")
        return Path(folder) / target.name if folder else target

    def seat_planes(self):
        return {clip: np.asarray(planes, float).reshape(-1, 4) for clip, planes in self.seats.items()}

    def clip_paths(self):
        if self.clips is None:
            return {}
        return dict(M.shown(self.clips, self.shown))

    def clip_entries(self):
        return {} if self.clips is None else M.clip_entries(self.clips)

    def clip_skin_matrices(self, path):
        resolved = self._resolve(path)
        st = resolved.stat()
        key = (str(resolved), st.st_mtime_ns, st.st_size)
        cached = self._clip_matrices_cache.get(key)
        if cached is None:
            glb = self.model.glb
            clip = M.load(resolved)
            cached = M.skin_matrices(glb, self.model.joints, glb.inverse_binds(),
                                     M.clip_worlds(glb, clip, clip.key_times()))
            cached.flags.writeable = False
            self._clip_matrices_cache[key] = cached
        return cached

    def corrective(self, name, clip=None, t=None, pose=None, convexes=None, max_passes=None):
        from . import corrective as C
        if any(r["name"] == name for r in self.corrective_requests):
            raise ValueError(f"corrective {name!r} is already declared")
        if (clip is None) == (pose is None) or (clip is not None and t is None):
            raise ValueError(f"corrective {name!r}: give the key as clip and t, or as a pose")
        if self.colliders is None:
            raise ValueError(f"corrective {name!r}: declare the outfit's colliders before baking")
        if clip is not None:
            entries = self.clip_entries()
            if clip not in entries:
                raise ValueError(f"corrective {name!r}: no clip {clip!r} in {self.clips}")
            seated = entries[clip].get("game", {}).get("state") == "seated"
            if seated and clip not in self.seated:
                raise ValueError(f"corrective {name!r}: outfit is not cleared for seated clip {clip!r}")
            if clip not in self.shown:
                raise ValueError(f"corrective {name!r}: game does not show the outfit in {clip!r}")
            if convexes is None:
                if seated and clip not in self.seats:
                    raise ValueError(f"corrective {name!r}: {clip!r} is seated and has no seat convex; pass convexes=[]")
                convexes = [self.seats[clip]] if clip in self.seats else []
        elif convexes is None:
            convexes = []
        request = dict(name=name, convexes=[np.asarray(c, float).reshape(-1, 4).tolist() for c in convexes],
                       max_passes=int(max_passes or C.MAX_PASSES))
        if clip is not None:
            request.update(clip=clip, t=float(t))
        else:
            request["pose"] = dict(matrices=np.asarray(pose, float).tolist())
        self.corrective_requests.append(request)

    def piece(self, piece_id, label, fabric):
        if any(p.id == piece_id or p.label == label for p in self.pieces):
            raise ValueError(f"piece {piece_id!r} or label {label} already exists")
        if fabric not in self.fabrics:
            raise ValueError(f"unknown fabric {fabric!r}; known: {sorted(self.fabrics)}")
        piece = Piece(self, piece_id, label, fabric, self.fabrics[fabric]["thickness"], self.model.joints)
        self.pieces.append(piece)
        return piece

    def joint_rest(self, name):
        glb = self.model.glb
        full = next(j for j in self.model.joints if name in (j, j.split(":")[-1]))
        return glb.world_rest()[glb.node_index(full)][:3, 3].copy()

    def get(self, piece_id):
        return next(p for p in self.pieces if p.id == piece_id)

    def over(self, outer, inner):
        self.get(outer), self.get(inner)
        if (outer, inner) not in self.layers:
            self.layers.append((outer, inner))

    def separate(self, outer, inner):
        self.get(outer), self.get(inner)
        if (outer, inner) not in self.separations:
            self.separations.append((outer, inner))

    def layer(self, outer, inner):
        self.over(outer, inner)
        if (outer, inner) not in self.layer_rules:
            self.layer_rules.append((outer, inner))

    def _digest(self):
        h = hashlib.sha256()
        for p in self.pieces:
            h.update(p.id.encode())
            h.update(p.fabric.encode())
            for array in (p.x, p.faces, p.r, p.w):
                h.update(np.ascontiguousarray(array).tobytes())
            for o in p.overrides:
                h.update(repr((o["name"], o["kind"], o["iterations"])).encode())
                h.update(o["mask"].tobytes())
                if o["value"] is not None:
                    h.update(o["value"].tobytes())
        h.update(json.dumps([self.layers, self.separations, self.layer_rules, self.corrective_requests]).encode())
        return h.hexdigest()

    def resolve(self, *, canonicalize=False):
        """Resolve derived maps in fixed dependency order:
        1. layer separation; 2. backstop from closed body; 3. layer rule; 4. d/R overrides; 5. canonical order (when built); 6. correctives.
        """
        digest = f"{self._digest()}:{int(canonicalize)}:{os.environ.get('GARMENT_CORRECTIVES', '')}"
        if self._resolved is not None and self._resolved[0] == digest:
            return self._resolved[1]
        pieces = {p.id: copy.copy(p) for p in self.pieces}
        for p in pieces.values():
            for name in ("x", "r", "d", "R", "b", "w"):
                setattr(p, name, getattr(p, name).copy())
            p.correctives = {}
            p.layer_d = None
            p.f = Fields(p)
        for p in pieces.values():
            if np.isnan(p.r).any():
                raise ValueError(f"{p.id}: r unset on {int(np.isnan(p.r).sum())} vertices")
        for outer, inner in self.separations:
            self._separate(pieces[outer], pieces[inner])
        for p in pieces.values():
            p.b, p.d, p.R, _ = B.backstop(p.x, p.faces, p.pins, self.body, p.thickness)
        for outer, inner in self.layer_rules:
            self._layer(pieces[outer], pieces[inner])
        for p in pieces.values():
            _overrides(p, p.d, p.R)
        ordered = [pieces[p.id] for p in self.pieces]
        if canonicalize:
            for p in ordered:
                _canonicalize_piece(p)
        records = []
        if canonicalize and self.corrective_requests and os.environ.get("GARMENT_CORRECTIVES") != "0":
            from . import corrective as C
            committed = self._committed()
            for request in self.corrective_requests:
                records.append(C.resolve(self, ordered, records, request, committed))
        self.corrective_records = {r["name"]: r for r in records}
        result = (ordered, records)
        self._resolved = (digest, result)
        return result

    def backstop_at(self, p, points, body):
        b, d, R, _ = B.backstop(points, p.faces, p.pins, body, p.thickness)
        if p.layer_d is not None:
            hit, values = p.layer_d
            d[hit] = values
        _overrides(p, d, R)
        return b, d, R

    def resolved_piece(self, piece_id):
        return next(p for p in self.resolve(canonicalize=False)[0] if p.id == piece_id)

    def _committed(self):
        path = self._committed_path()
        if os.environ.get("GARMENT_REBAKE") == "1" or not path.is_file():
            return None
        try:
            return CK.read_sidecar(path.read_bytes())
        except ValueError:
            return None

    def fit_room(self, *pieces, near_m=0.06):
        """Raise each free vertex's r across all shown clips for edge stretch, body clearance, and collider reach."""
        from .colliders import Rig, reach_need, read as read_colliders
        built = {q.id: q for q in self.resolve(canonicalize=False)[0]}
        body = self.body
        glb = self.model.glb
        state = {}
        for p in pieces:
            q = built[p.id]
            fabric = self.fabrics[p.fabric]
            pins = q.pins
            order, values = top_influences(q.w)
            w = np.zeros_like(q.w)
            np.add.at(w, (np.arange(len(w))[:, None], order), values)
            e = M.edges(q.faces)
            e = e[~(pins[e[:, 0]] & pins[e[:, 1]])]
            length = np.linalg.norm(q.x[e[:, 0]] - q.x[e[:, 1]], axis=1)
            kinds = M.classify_edges(q.x, q.faces, np.flatnonzero(pins))
            weft = fabric["weft_max_strain"] if fabric.get("weft_max_strain", 0) > 0 else fabric["max_edge_strain"]
            limit = np.array([fabric["max_edge_strain"] if kinds[(int(a), int(b))] == M.EDGE_WARP else weft
                              for a, b in e])
            state[p.id] = dict(q=q, pins=pins, w=w, e=e, length=length, limit=limit,
                               excess=np.zeros(len(e)), need=np.zeros(len(q.x)))
        posed_clips = []
        for clip_name, path in self.clip_paths().items():
            matrices = self.clip_skin_matrices(path)
            refs = {}
            for p in pieces:
                st = state[p.id]
                e = st["e"]
                ref = M.skin_points(st["q"].x, st["w"], matrices)
                span = np.linalg.norm(ref[:, e[:, 0]] - ref[:, e[:, 1]], axis=2).max(0)
                st["excess"] = np.maximum(st["excess"], span - st["length"] * (1 + st["limit"]))
                refs[p.id] = ref
            posed_clips.append((clip_name, matrices, refs))
        for p in pieces:
            st = state[p.id]
            st["r_floor"] = _stretch_r(st["q"], st["e"], st["excess"])
        shapes = read_colliders(self.colliders) if self.colliders and self.colliders.is_file() else None
        rig = Rig.from_glb(glb) if shapes is not None else None
        for clip_name, matrices, refs in posed_clips:
            skin = M.skin_points(body.points, body.weights, matrices)
            trees = [cKDTree(skin[k]) for k in range(len(skin))]
            for k in range(len(skin)):
                bvh = None
                try:
                    for p in pieces:
                        st = state[p.id]
                        free = ~st["pins"]
                        ref = refs[p.id]
                        gap, _ = trees[k].query(ref[k])
                        floor = np.maximum(st["r_floor"], st["need"])
                        close = np.flatnonzero(free & (gap < near_m) & (gap + p.thickness > floor))
                        if len(close):
                            if bvh is None:
                                bvh = H.MeshBvh(skin[k], body.faces)
                            depth = bvh.reach_violation(ref[k][close], np.full(len(close), 1e-9), p.thickness)
                            st["need"][close] = np.maximum(st["need"][close], depth)
                finally:
                    if bvh is not None:
                        bvh.close()
            for p in pieces:
                st = state[p.id]
                if shapes is not None and clip_name not in self.seats:
                    col_need = reach_need(shapes, rig, st["q"].x, st["w"], p.thickness, matrices)
                    st["need"] = np.where(~st["pins"], np.maximum(st["need"], col_need), st["need"])
        passes = 2 if self.layer_rules else 1
        capped = {p.id: np.zeros(len(p.x), bool) for p in pieces}
        for pass_idx in range(passes):
            if pass_idx > 0:
                built = {q.id: q for q in self.resolve(canonicalize=False)[0]}
            for p in pieces:
                q = built[p.id]
                st = state[p.id]
                if passes > 1:
                    capped[p.id] |= ~q.pins & (q.r < p.r - 1e-6)
                    r = _stretch_r(q, st["e"], st["excess"], capped[p.id])
                else:
                    r = st["r_floor"]
                p.paint("r", ~q.pins & ~p.pins, np.maximum(r, np.where(st["need"] > 0, st["need"] + 1e-6, 0)))

    def _separate(self, o, i):
        t = o.thickness + i.thickness
        deficit = np.inf
        while True:
            o_b, g, (g_in, face_in) = self._layer_gaps(o, i)
            want = np.where(np.isfinite(g) & ~o.pins, t - g, 0.0)
            short = np.flatnonzero(np.isfinite(g_in) & ~i.pins & (g_in < t))
            for v in short:
                corners = o.faces[face_in[v]]
                want[corners] = np.maximum(want[corners], np.where(o.pins[corners], 0.0, t - g_in[v]))
            thin = want > 0
            if not thin.any():
                break
            missing = float(np.sum(want[thin]))
            if missing >= deficit or (short.size and not thin[o.faces[face_in[short]]].any()):
                raise ValueError(f"separate {o.id} over {i.id}: cannot open gap at {np.flatnonzero(thin)[:12].tolist()}")
            deficit = missing
            o.x = o.x - np.where(thin, want + SEPARATE_RESOLUTION, 0)[:, None] * o_b

    def _layer_gaps(self, o, i):
        a, b = copy.copy(o), copy.copy(i)
        for p in (a, b):
            p.w = p.w.copy()
            p.b = B.directions(p.x, p.faces, self.body)
        (gap_o, face_o, bary_o), (gap_i, face_i, bary_i) = self._share_weights(a, b)
        return (a.b, self._narrowest(a, b, gap_o, face_o, bary_o),
                (self._narrowest(b, a, gap_i, face_i, bary_i, sign=-1.0), face_i))

    def _layer(self, o, i):
        t = o.thickness + i.thickness
        (gap_o, face_o, bary_o), (gap_i, face_i, bary_i) = self._share_weights(o, i)
        g_o = self._narrowest(o, i, gap_o, face_o, bary_o)
        g_i = self._narrowest(i, o, gap_i, face_i, bary_i, sign=-1.0)
        hit_o = np.isfinite(g_o) & ~o.pins
        o.d[hit_o] = np.maximum((g_o[hit_o] - t) / 2, 0)
        o.layer_d = (hit_o, o.d[hit_o].copy())
        hit_i = np.isfinite(g_i) & ~i.pins
        i.r[hit_i] = np.minimum(i.r[hit_i], np.maximum((g_i[hit_i] - t) / 2, 0))
        reach = np.minimum(o.d, o.r)
        _apply_layer_r_cap(i.r, i.faces, face_o, bary_o, g_o, reach, t)

    def _share_weights(self, o, i):
        rays_o = layer_rays(o, i, self.body.closest(o.x)[2])
        rays_i = layer_rays(i, o, np.full(len(i.x), np.inf), sign=-1.0)
        _, face_o, bary_o = rays_o
        _, face_i, bary_i = rays_i
        hit = np.flatnonzero(face_o >= 0)
        r_at = np.einsum("nk,nk->n", bary_o[hit], i.r[i.faces[face_o[hit]]])
        follow_inner = hit[(r_at == 0) & ~o.pins[hit]]
        total, count = np.zeros_like(i.w), np.zeros(len(i.x))
        for v in hit[r_at > 0]:
            corners = i.faces[face_o[v]]
            bw = bary_o[v]
            for c, w in zip(corners, bw):
                if not i.pins[c] and w > 1e-12:
                    total[c] += w * o.w[v]
                    count[c] += w
        under = np.flatnonzero((face_i >= 0) & ~i.pins)
        total[under] += np.einsum("nk,nkj->nj", bary_i[under], o.w[o.faces[face_i[under]]])
        count[under] += 1.0
        direct = np.zeros(len(i.x), bool)
        direct[under] = True
        full = direct | (count >= 1.0)
        partial = ~full & (count > 0.0)
        i.w[full] = total[full] / count[full, None]
        i.w[partial] = total[partial] + (1.0 - count[partial, None]) * i.w[partial]
        o.w[follow_inner] = np.einsum("nk,nkj->nj", bary_o[follow_inner], i.w[i.faces[face_o[follow_inner]]])
        return rays_o, rays_i

    def _narrowest(self, a, b, gap, face, bary, sign=1.0):
        out = np.where(face >= 0, gap, np.inf)
        if self.clips is None or not (face >= 0).any():
            return out
        hit = np.flatnonzero(face >= 0)
        dense = []
        for piece in (a, b):
            order, values = top_influences(piece.w)
            w = np.zeros_like(piece.w)
            np.add.at(w, (np.arange(len(w))[:, None], order), values)
            dense.append(w)
        for _, path in self.clip_paths().items():
            matrices = self.clip_skin_matrices(path)
            pa = M.skin_points(a.x[hit], dense[0][hit], matrices)
            da = M.skin_directions(a.b[hit], dense[0][hit], matrices)
            corners = b.faces[face[hit]]
            pb = M.skin_points(b.x, dense[1], matrices)
            point = np.einsum("nk,fnkj->fnj", bary[hit], pb[:, corners])
            g = np.einsum("fnj,fnj->fn", point - pa, sign * da).min(0)
            out[hit] = np.minimum(out[hit], g)
        return out

    def sidecar(self, pieces, records):
        nodes, joints, ibm = CK.skeleton(self.model.glb)
        return CK.Sidecar(nodes=nodes, joints=joints, inverse_binds=ibm, pieces=[p.built() for p in pieces],
                          layers=list(self.layers), correctives=list(records))

    def built(self):
        pieces, records = self.resolve(canonicalize=True)
        return self.sidecar(pieces, records)

    def write(self, path=None):
        """Write the minimal `.cloth.glb` sidecar (unchanged bytes are not rewritten) and return its path."""
        data = CK.write_sidecar(self.built())
        out = Path(path) if path is not None else self.sidecar_path()
        out.parent.mkdir(parents=True, exist_ok=True)
        if not out.is_file() or out.read_bytes() != data:
            out.write_bytes(data)
        return out


def _cap_barycentric_r(r_vals, bw, budget):
    if float(np.dot(bw, r_vals)) <= budget + 1e-12:
        return None
    if budget <= 0.0:
        return 0.0
    active = [(float(r_vals[k]), float(bw[k])) for k in range(len(r_vals)) if bw[k] > 1e-12 and r_vals[k] > 0.0]
    active.sort()
    rem_budget = float(budget)
    rem_w = sum(w for _, w in active)
    for r_k, w_k in active:
        if r_k * rem_w <= rem_budget:
            rem_budget -= r_k * w_k
            rem_w -= w_k
        else:
            return max(0.0, rem_budget / rem_w)
    return None


def _apply_layer_r_cap(r, faces, face_o, bary_o, g_o, reach, t):
    for v in np.flatnonzero(np.isfinite(g_o)):
        corners = faces[face_o[v]]
        bw = bary_o[v]
        budget = max(float(g_o[v] - t - reach[v]), 0.0)
        cap = _cap_barycentric_r(r[corners], bw, budget)
        if cap is None:
            continue
        for c, w in zip(corners, bw):
            if w > 1e-12 and r[c] > cap:
                r[c] = cap
