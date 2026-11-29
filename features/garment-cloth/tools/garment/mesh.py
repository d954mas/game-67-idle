"""Render models, sim-mesh construction, topology queries, skinning, and render-mesh binding.

All positions are in rest model space (Y-up metres) with counter-clockwise triangles facing away from the body.
"""
from collections import defaultdict, deque
import importlib.util
import json
from pathlib import Path

import numpy as np
from scipy.sparse import coo_matrix, csr_matrix
from scipy.sparse.csgraph import connected_components, dijkstra
from scipy.spatial import cKDTree

from . import host as H

STUDIO = Path(__file__).resolve().parents[4]
LABEL = "_CLOTH_PIECE"
COINCIDENT_M = 1e-6
EDGE_WARP, EDGE_WEFT, EDGE_DIAG = 0, 1, 2
PATH_STRETCH = 2 / np.sqrt(3)
SHARED_GLB = STUDIO / "ai_studio/assets/tools/blender/lib/glb.py"


def _shared_glb():
    spec = importlib.util.spec_from_file_location("garment_shared_glb", SHARED_GLB)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


G = _shared_glb()
_MANIFEST_CACHE = {}


def load(path):
    """Load a glTF/GLB file through the shared Studio GLB library."""
    return G.Glb.load(path)


def _manifest(path):
    p = Path(path).resolve()
    st = p.stat()
    key = (p, st.st_mtime_ns, st.st_size)
    cached = _MANIFEST_CACHE.get(p)
    if cached is not None and cached[0] == key:
        return cached[1]
    doc = json.loads(p.read_text(encoding="utf-8"))
    _MANIFEST_CACHE[p] = (key, doc)
    return doc


# ---------------------------------------------------------------------------
# Render model & skinning
# ---------------------------------------------------------------------------

class RenderModel:
    """A skinned render model: primitives by material name, cloth labels, rest positions, and dense skin weights."""

    def __init__(self, path):
        self.path = Path(path)
        self.glb = load(path)
        self.joints = self.glb.skin_joints()
        self.primitives = self.glb.json["meshes"][0]["primitives"]
        if len(self.glb.json["meshes"]) != 1:
            raise ValueError(f"{path}: expected one mesh")
        self.materials = [self.glb.json["materials"][p["material"]]["name"] for p in self.primitives]
        self.positions = [self.glb.accessor(p["attributes"]["POSITION"]) for p in self.primitives]
        self.faces = [self.glb.accessor(p["indices"], False).reshape(-1, 3) for p in self.primitives]
        self.labels = [self.glb.accessor(p["attributes"][LABEL]).ravel() if LABEL in p["attributes"]
                       else np.zeros(len(x)) for p, x in zip(self.primitives, self.positions)]
        for material, label in zip(self.materials, self.labels):
            if np.any(label < 0) or np.any(label != np.round(label)):
                raise ValueError(f"{path}/{material}: {LABEL} must hold non-negative integers")
        self.labels = [label.astype(np.int64) for label in self.labels]

    def primitive(self, material):
        found = [k for k, m in enumerate(self.materials) if m == material]
        if len(found) != 1:
            raise ValueError(f"{self.path}: expected one {material!r} primitive, found {len(found)}")
        return found[0]

    def weights(self, k):
        ids, w = self.glb.skin_streams(self.primitives[k])
        out = np.zeros((len(self.positions[k]), len(self.joints)))
        if ids is not None:
            np.add.at(out, (np.arange(len(out))[:, None], ids), w)
        return out

    def unlabelled_points(self):
        return np.concatenate([x[label == 0] for x, label in zip(self.positions, self.labels)])

    def marks(self, label):
        """Per primitive (None where absent): labelled, height (0 top..1 bottom), split, and seam masks."""
        regions = [f[(lab == label)[f].any(1)] if np.any(lab == label) else None for f, lab in zip(self.faces, self.labels)]
        y = np.concatenate([x[np.unique(r), 1] for x, r in zip(self.positions, regions) if r is not None])
        top, span = y.max(), max(np.ptp(y), 1e-12)
        unlabelled = cKDTree(self.unlabelled_points())
        out = []
        for x, f, lab, region in zip(self.positions, self.faces, self.labels, regions):
            if region is None:
                out.append(None)
                continue
            labelled = lab == label
            height = np.full(len(x), np.nan)
            used = np.unique(region)
            height[used] = (top - x[used, 1]) / span
            seam = np.zeros(len(x), bool)
            mixed = region[(lab[region] == 0).any(1)]
            seam[mixed.ravel()] = True
            gap, _ = unlabelled.query(x, distance_upper_bound=COINCIDENT_M)
            out.append(dict(labelled=labelled, height=height, split=labelled & np.isfinite(gap), seam=seam & labelled))
        return out

    def piece(self, label, material, outer=None):
        return RenderPiece(self, label, self.primitive(material), outer)


class Surface:
    """A triangle surface with dense skin weights on joints, used as a weights transfer source."""

    def __init__(self, points, faces, weights, joints):
        self.points, self.faces = np.asarray(points, float), np.asarray(faces, np.int64)
        self.weights, self.joints = np.asarray(weights, float), list(joints)


class RenderPiece:
    """The labelled render region of one cloth piece and its outer sewn sheet."""

    def __init__(self, model, label, k, outer=None):
        self.model, self.label, self.k = model, int(label), k
        self.positions, label_k = model.positions[k], model.labels[k]
        self.labelled = label_k == self.label
        faces = model.faces[k]
        self.region = faces[self.labelled[faces].any(1)]
        if not len(self.region):
            raise ValueError(f"{model.path}: piece label {label} has no {model.materials[k]!r} triangles")
        marks = model.marks(label)[k]
        self.height, self.split, self.seam = marks["height"], marks["split"], marks["seam"]
        outer_region = outer_faces(self.positions, self.region, outer)
        self.sheet_points, self.sheet_faces, self.sheet_render, kept = sewn_sheet(self.positions, outer_region)
        self.sheet_dropped = int(len(outer_region) - len(kept))
        self.weights = model.weights(k)

    @property
    def sewn(self):
        return ~self.labelled | self.split

    def surface(self):
        return Surface(self.sheet_points, self.sheet_faces, self.weights[self.sheet_render], self.model.joints)


def skin_matrices(glb, joints, inverse_binds, worlds):
    nodes = [glb.node_index(name) for name in joints]
    return np.stack([worlds[n] for n in nodes], axis=1) @ np.asarray(inverse_binds, float)[None]


def clip_worlds(glb, clip, times):
    return glb.posed_worlds(clip.channels(0), times)


def rest_worlds(glb):
    return {i: m[None] for i, m in glb.world_rest().items()}


def clip_entries(manifest):
    return {a["name"]: a for a in _manifest(manifest)["animations"]}


def clips(manifest):
    manifest = Path(manifest).resolve()
    doc = _manifest(manifest)
    first = doc["animations"][0]["resource"]
    root = next(a for a in manifest.parents if (a / first).is_file())
    return [(a["name"], root / a["resource"]) for a in doc["animations"]]


def seated(manifest):
    return {a["name"] for a in _manifest(manifest)["animations"] if a.get("game", {}).get("state") == "seated"}


def gameplay(manifest):
    return {a["name"] for a in _manifest(manifest)["animations"] if a.get("game", {}).get("gameplay")}


def gated(manifest, cleared, places=()):
    names = [name for name, _ in clips(manifest)]
    unknown = sorted((set(places) | set(cleared)) - set(names))
    if unknown:
        raise ValueError(f"clips {unknown} are not in {manifest}")
    seats = seated(manifest)
    wanted = (gameplay(manifest) | set(places)) - seats | set(cleared)
    return [name for name in names if name in wanted]


def shown(manifest, names):
    names = set(names)
    return [(name, path) for name, path in clips(manifest) if name in names]


def skin_points(points, weights, matrices):
    """Linear blend skinning of rest points (V, 3) with dense weights (V, J) by matrices (frames, J, 4, 4)."""
    w_arr = np.asarray(weights, float)
    f_count, v_count = len(matrices), len(points)
    used = np.flatnonzero(w_arr.any(0))
    if not len(used) or not f_count or not v_count:
        return np.zeros((f_count, v_count, 3), dtype=np.float64)
    hom = np.empty((v_count, 4), dtype=np.float64)
    hom[:, :3] = points
    hom[:, 3] = 1.0
    out_vf = np.zeros((v_count, f_count * 3), dtype=np.float64)
    for j in used:
        wj = w_arr[:, j]
        vs = np.flatnonzero(wj)
        mj = np.ascontiguousarray(matrices[:, j, :3, :].transpose(2, 0, 1).reshape(4, f_count * 3))
        out_vf[vs] += (hom[vs] * wj[vs, None]) @ mj
    return np.ascontiguousarray(out_vf.reshape(v_count, f_count, 3).transpose(1, 0, 2))


def skin_directions(directions, weights, matrices):
    """Unit directions skinned by each vertex's blended linear transform, (frames, V, 3)."""
    w_arr = np.asarray(weights, float)
    f_count, v_count = len(matrices), len(directions)
    used = np.flatnonzero(w_arr.any(0))
    if not len(used) or not f_count or not v_count:
        return np.zeros((f_count, v_count, 3), dtype=np.float64)
    d_arr = np.asarray(directions, float)
    out_vf = np.zeros((v_count, f_count * 3), dtype=np.float64)
    for j in used:
        wj = w_arr[:, j]
        vs = np.flatnonzero(wj)
        mj = np.ascontiguousarray(matrices[:, j, :3, :3].transpose(2, 0, 1).reshape(3, f_count * 3))
        out_vf[vs] += (d_arr[vs] * wj[vs, None]) @ mj
    out = np.ascontiguousarray(out_vf.reshape(v_count, f_count, 3).transpose(1, 0, 2))
    return out / np.maximum(np.linalg.norm(out, axis=2, keepdims=True), 1e-12)


# ---------------------------------------------------------------------------
# Sim sheet construction (outer shell, simplification, quality improvement)
# ---------------------------------------------------------------------------

def outer_faces(positions, faces, shell):
    if shell is None:
        return faces
    a, b, c = positions[faces].transpose(1, 0, 2)
    normal = np.cross(b - a, c - a)
    if "axis_xz_m" in shell:
        center = np.asarray(shell["axis_xz_m"], dtype=float)
        if center.shape != (2,) or not np.isfinite(center).all():
            raise ValueError("invalid skirt axis")
        outward = (a + b + c) / 3
        outward[:, [0, 2]] -= center
        outward[:, 1] = 0
    else:
        axis = np.asarray(shell["outward"], dtype=float)
        if axis.shape != (3,) or not np.isfinite(axis).all() or np.linalg.norm(axis) == 0:
            raise ValueError("invalid outer surface direction")
        outward = np.broadcast_to(axis, normal.shape)
    projection = np.einsum("ij,ij->i", normal, outward)
    cutoff = shell.get("min_cosine", 0.0)
    if type(cutoff) not in (float, int) or not 0 <= cutoff < 1:
        raise ValueError("outer surface min_cosine must be a number in [0, 1)")
    if cutoff:
        projection = projection - cutoff * np.linalg.norm(normal, axis=1) * np.linalg.norm(outward, axis=1)
    return faces[projection > 0]


def sewn_sheet(positions, triangles):
    """Largest edge-sewn triangle component; split edges stay separate at vents even when positions coincide."""
    welded, inverse = np.unique(np.round(positions, 7), axis=0, return_inverse=True)
    ids = inverse[triangles]
    area = np.cross(welded[ids[:, 1]] - welded[ids[:, 0]], welded[ids[:, 2]] - welded[ids[:, 0]])
    keep = np.linalg.norm(area, axis=1) >= 2e-8
    ids, source = ids[keep], triangles[keep]
    parent = list(range(3 * len(ids)))

    def root(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    def join(a, b):
        parent[root(a)] = root(b)

    edge_map = defaultdict(list)
    for face, values in enumerate(ids):
        for k, a in enumerate(values):
            q = (k + 1) % 3
            b = values[q]
            edge_map[min(a, b), max(a, b)].append((int(a), int(b), 3 * face + k, 3 * face + q))

    face_pairs = []
    for sides in edge_map.values():
        if len(sides) == 2:
            left, right = sides
            if left[0] == right[1]:
                join(left[2], right[3])
                join(left[3], right[2])
                face_pairs.append((left[2] // 3, right[2] // 3))
    if not face_pairs:
        raise ValueError("garment has no connected triangle sheet")
    pairs = np.asarray(face_pairs)
    graph = coo_matrix((np.ones(len(pairs)), pairs.T), shape=(len(ids), len(ids)))
    _, parts = connected_components(graph, directed=False)
    sizes = np.bincount(parts, weights=np.linalg.norm(area[keep], axis=1))
    selected = np.where(parts == np.argmax(sizes))[0]
    corners = (3 * selected[:, None] + np.arange(3)).ravel()
    _, first, vertices = np.unique([root(int(i)) for i in corners], return_index=True, return_inverse=True)
    originals = source.ravel()[corners[first]]
    return positions[originals], vertices.reshape(-1, 3), originals, source[selected]


def simplify(points, triangles, budget):
    source_points = points.copy()
    owners = np.arange(len(points))
    while len(points) > budget:
        a, b, c = points[triangles].transpose(1, 0, 2)
        face_normals_arr = np.cross(b - a, c - a)
        face_sets = [set() for _ in points]
        neighbors = [set() for _ in points]
        for i, (a, b, c) in enumerate(triangles):
            for x, y, z in ((a, b, c), (b, c, a), (c, a, b)):
                face_sets[x].add(i)
                neighbors[x].update((y, z))
        all_edges = np.sort(np.concatenate([triangles[:, [0, 1]], triangles[:, [1, 2]], triangles[:, [2, 0]]]), axis=1)
        e, counts = np.unique(all_edges, return_counts=True, axis=0)
        bnd = set(e[counts == 1].ravel())
        if max(counts) > 2:
            raise ValueError("nonmanifold reduction input")
        lengths = np.linalg.norm(points[e[:, 0]] - points[e[:, 1]], axis=1)
        occupied, moved = set(), {}
        mapping = np.arange(len(points))
        for i in np.argsort(lengths, kind="stable"):
            x, y = e[i]
            if x in occupied or y in occupied or (x in bnd and y in bnd and counts[i] != 1):
                continue
            if len(neighbors[x] & neighbors[y]) != counts[i]:
                continue
            middle = (points[x] + points[y]) * 0.5
            if (x in bnd) != (y in bnd):
                middle = points[x if x in bnd else y]
            affected = sorted(face_sets[x] ^ face_sets[y])
            if not affected:
                continue
            tr = triangles[affected]
            pos = points[tr].copy()
            pos[(tr == x) | (tr == y)] = middle
            new = np.cross(pos[:, 1] - pos[:, 0], pos[:, 2] - pos[:, 0])
            length = np.linalg.norm(new, axis=1)
            old = face_normals_arr[affected]
            if np.any(length < 2e-8) or np.any(np.einsum("ij,ij->i", new, old) <= 0.1 * length * np.linalg.norm(old, axis=1)):
                continue
            moved[x] = middle
            mapping[y] = x
            occupied.update(neighbors[x] | neighbors[y] | {x, y})
            if len(points) - len(moved) == budget:
                break
        if not moved:
            raise ValueError(f"cannot reach {budget} vertices while preserving seams and face orientation ({len(points)} remain)")
        points = points.copy()
        for i, v in moved.items():
            points[i] = v
        triangles = mapping[triangles]
        valid = (triangles[:, 0] != triangles[:, 1]) & (triangles[:, 1] != triangles[:, 2]) & (triangles[:, 0] != triangles[:, 2])
        used, triangles = np.unique(triangles[valid], return_inverse=True)
        owners = np.searchsorted(used, mapping[owners])
        points, triangles = points[used], triangles.reshape(-1, 3)
    if len(points) < budget:
        points, triangles = subdivide_long_edges(points, triangles, max_edge_m=0.070, max_vertices=budget)
    points, triangles = improve_mesh_quality(points, triangles, source_points=source_points, iterations=10)
    return points, triangles, owners


def subdivide_long_edges(points, faces, max_edge_m, *, max_vertices=512):
    """Bisect the longest triangle edges until all edges <= max_edge_m or vertex budget is reached."""
    if max_edge_m <= 0.0:
        raise ValueError("max_edge_m must be positive")
    pts = [np.asarray(p, dtype=np.float64) for p in points]
    tris = [list(map(int, t)) for t in faces]
    while len(pts) < max_vertices:
        best_e = None
        best_len2 = max_edge_m * max_edge_m
        edge_tris = {}
        for ti, (a, b, c) in enumerate(tris):
            for u, v in ((a, b), (b, c), (c, a)):
                key = (u, v) if u < v else (v, u)
                edge_tris.setdefault(key, []).append(ti)
        for key in edge_tris:
            u, v = key
            d = pts[v] - pts[u]
            len2 = float(d @ d)
            if len2 > best_len2:
                best_len2 = len2
                best_e = key
        if best_e is None:
            break
        u, v = best_e
        mid = len(pts)
        pts.append(0.5 * (pts[u] + pts[v]))
        new_tris = []
        to_split = set(edge_tris[best_e])
        for ti, tri in enumerate(tris):
            if ti not in to_split:
                new_tris.append(tri)
                continue
            a, b, c = tri
            if (a, b) == (u, v) or (a, b) == (v, u):
                new_tris.extend(([a, mid, c], [mid, b, c]))
            elif (b, c) == (u, v) or (b, c) == (v, u):
                new_tris.extend(([a, b, mid], [a, mid, c]))
            else:
                new_tris.extend(([a, b, mid], [mid, b, c]))
        tris = new_tris
    return np.asarray(pts, dtype=np.float64), np.asarray(tris, dtype=np.int32)


def improve_mesh_quality(points, faces, *, source_points=None, iterations=8, min_crease_cos=0.65):
    return H.improve_mesh_quality(points, faces, source_points=source_points, iterations=iterations,
                                  min_crease_cos=min_crease_cos)


# ---------------------------------------------------------------------------
# Sim mesh geometry & topology
# ---------------------------------------------------------------------------

def _closest_on_triangles(p, a, b, c):
    ab, ac, ap = b - a, c - a, p - a
    d1, d2 = np.einsum("ij,ij->i", ab, ap), np.einsum("ij,ij->i", ac, ap)
    bp = p - b
    d3, d4 = np.einsum("ij,ij->i", ab, bp), np.einsum("ij,ij->i", ac, bp)
    cp = p - c
    d5, d6 = np.einsum("ij,ij->i", ab, cp), np.einsum("ij,ij->i", ac, cp)
    va, vb, vc = d3 * d6 - d5 * d4, d5 * d2 - d1 * d6, d1 * d4 - d3 * d2
    with np.errstate(divide="ignore", invalid="ignore"):
        denom = va + vb + vc
        v, w = vb / denom, vc / denom
        bary = np.column_stack([1 - v - w, v, w])
        t_ab, t_ac = d1 / (d1 - d3), d2 / (d2 - d6)
        t_bc = (d4 - d3) / ((d4 - d3) + (d5 - d6))
    cases = [((d1 <= 0) & (d2 <= 0), np.array([1, 0, 0])), ((d3 >= 0) & (d4 <= d3), np.array([0, 1, 0])),
             ((d6 >= 0) & (d5 <= d6), np.array([0, 0, 1]))]
    out = bary.copy()
    edge_cases = [((vc <= 0) & (d1 >= 0) & (d3 <= 0), lambda t: np.column_stack([1 - t, t, 0 * t]), t_ab),
                  ((vb <= 0) & (d2 >= 0) & (d6 <= 0), lambda t: np.column_stack([1 - t, 0 * t, t]), t_ac),
                  ((va <= 0) & (d4 - d3 >= 0) & (d5 - d6 >= 0), lambda t: np.column_stack([0 * t, 1 - t, t]), t_bc)]
    done = np.zeros(len(p), bool)
    for mask, corner in cases:
        m = mask & ~done
        out[m] = corner
        done |= m
    for mask, make, t in edge_cases:
        m = mask & ~done
        if m.any():
            out[m] = make(t[m])
        done |= m
    point = out[:, :1] * a + out[:, 1:2] * b + out[:, 2:] * c
    return point, out


def surface_index(vertices, faces):
    """Precomputed triangle centroid index for repeated closest_surface_points queries on one mesh."""
    vertices, faces = np.asarray(vertices, float), np.asarray(faces)
    tri = vertices[faces]
    centers = tri.mean(1)
    radius = np.linalg.norm(tri - centers[:, None], axis=2).max(1)
    return tri, centers, radius, float(radius.max()) if len(radius) else 0.0, cKDTree(centers)


def closest_surface_points(points, vertices, faces, index=None):
    """Exact closest point on a triangle mesh: (face, barycentrics, distance) per query point."""
    points = np.asarray(points, float)
    tri, centers, radius, rmax, tree = surface_index(vertices, faces) if index is None else index
    _, near = tree.query(points, k=min(8, len(tri)))
    near = near.reshape(len(points), -1)
    best_face = np.zeros(len(points), int)
    best_bary = np.zeros((len(points), 3))
    best = np.full(len(points), np.inf)

    def consider(rows, cand):
        q, bary = _closest_on_triangles(points[rows], tri[cand, 0], tri[cand, 1], tri[cand, 2])
        d = np.linalg.norm(points[rows] - q, axis=1)
        better = d < best[rows]
        r = rows[better]
        best[r], best_face[r], best_bary[r] = d[better], cand[better], bary[better]

    every = np.arange(len(points))
    for k in range(near.shape[1]):
        consider(every, near[:, k])
    for i, cand in enumerate(tree.query_ball_point(points, best + rmax)):
        cand = np.asarray(cand, int)
        cand = cand[np.linalg.norm(centers[cand] - points[i], axis=1) - radius[cand] <= best[i]]
        if len(cand):
            consider(np.full(len(cand), i), cand)
    return best_face, best_bary, best


def edges(faces):
    f = np.asarray(faces, np.int64).reshape(-1, 3)
    return np.unique(np.sort(np.concatenate([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]]), axis=1), axis=0)


def edge_graph(points, faces):
    e = edges(faces)
    length = np.linalg.norm(points[e[:, 0]] - points[e[:, 1]], axis=1)
    n = len(points)
    return csr_matrix((np.r_[length, length], (np.r_[e[:, 0], e[:, 1]], np.r_[e[:, 1], e[:, 0]])), shape=(n, n))


def geodesic(points, faces, sources, limit=np.inf):
    sources = np.flatnonzero(np.asarray(sources)) if np.asarray(sources).dtype == bool else np.asarray(sources, int)
    if not len(sources):
        return np.full(len(points), np.inf)
    return dijkstra(edge_graph(points, faces), indices=sources, min_only=True, limit=limit)


def geodesic_depth(points, faces, pins):
    """Shortest edge-path distance from pinned vertices: (distance_m, normalized_01)."""
    pts = np.asarray(points, dtype=np.float64)
    if pts.ndim != 2 or pts.shape[1] != 3 or not np.isfinite(pts).all():
        raise ValueError("invalid proxy vertex coordinates")
    pin_set = sorted({int(p) for p in pins})
    if not pin_set:
        raise ValueError("geodesic_depth requires at least one pinned vertex")
    if any(not 0 <= p < len(pts) for p in pin_set):
        raise ValueError("pin index out of range")
    dist = geodesic(pts, faces, pin_set)
    if not np.isfinite(dist).all():
        raise ValueError("disconnected proxy island has no pinned seam vertex")
    span = float(dist.max())
    return dist, (dist / span if span > 1e-12 else np.zeros_like(dist))


def classify_edges(points, faces, pins, *, uv=None):
    """Classify each undirected edge (min(a,b), max(a,b)) into WARP (0), WEFT (1), or DIAG (2)."""
    pts = np.asarray(points, dtype=np.float64)
    e = edges(faces)
    kinds = {}
    if uv is not None:
        coords = np.asarray(uv, dtype=np.float64)
        if coords.shape != (len(pts), 2) or not np.isfinite(coords).all():
            raise ValueError("uv must be finite (N, 2)")
        for a, b in e:
            du = abs(float(coords[b, 0] - coords[a, 0]))
            dv = abs(float(coords[b, 1] - coords[a, 1]))
            if dv >= 2.0 * du and dv > 1e-9:
                kinds[(int(a), int(b))] = EDGE_WARP
            elif du >= 2.0 * dv and du > 1e-9:
                kinds[(int(a), int(b))] = EDGE_WEFT
            else:
                kinds[(int(a), int(b))] = EDGE_DIAG
        return kinds
    dist_m, _ = geodesic_depth(pts, faces, pins)
    for a, b in e:
        length = float(np.linalg.norm(pts[b] - pts[a]))
        slope = abs(float(dist_m[b] - dist_m[a])) / max(length, 1e-12)
        if slope >= 0.72:
            kinds[(int(a), int(b))] = EDGE_WARP
        elif slope <= 0.28:
            kinds[(int(a), int(b))] = EDGE_WEFT
        else:
            kinds[(int(a), int(b))] = EDGE_DIAG
    return kinds


def neighbours(faces, n):
    e = edges(faces)
    return csr_matrix((np.ones(2 * len(e), bool), (np.r_[e[:, 0], e[:, 1]], np.r_[e[:, 1], e[:, 0]])), shape=(n, n))


def components(faces, n):
    return connected_components(neighbours(faces, n), directed=False)[1]


def boundary_edges(faces):
    f = np.asarray(faces, np.int64).reshape(-1, 3)
    pairs = np.sort(np.concatenate([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]]), axis=1)
    e, count = np.unique(pairs, axis=0, return_counts=True)
    return e[count == 1]


def boundary(faces, n):
    out = np.zeros(n, bool)
    out[boundary_edges(faces).ravel()] = True
    return out


def face_normals(points, faces):
    a, b, c = points[faces].transpose(1, 0, 2)
    return np.cross(b - a, c - a)


def vertex_normals(points, faces):
    n = np.zeros_like(points, dtype=float)
    fn = face_normals(points, faces)
    for k in range(3):
        np.add.at(n, faces[:, k], fn)
    return n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12)


def closest(points, surface_points, surface_faces):
    return closest_surface_points(np.asarray(points, float).reshape(-1, 3), surface_points, surface_faces)


def ray_hits(origins, directions, points, faces, max_t=np.inf):
    """First hit of each ray on the triangles, either side: (t, face, barycentrics); t = inf where none."""
    origins, directions = np.asarray(origins, float).reshape(-1, 3), np.asarray(directions, float).reshape(-1, 3)
    a, b, c = points[faces].transpose(1, 0, 2)
    e1, e2 = b - a, c - a
    best_t = np.full(len(origins), np.inf)
    best_f = np.full(len(origins), -1)
    best_b = np.zeros((len(origins), 3))
    for i, (o, d) in enumerate(zip(origins, directions)):
        p = np.cross(d, e2)
        det = np.einsum("ij,ij->i", e1, p)
        ok = np.abs(det) > 1e-14
        inv = np.where(ok, 1 / np.where(ok, det, 1), 0)
        s = o - a
        u = np.einsum("ij,ij->i", s, p) * inv
        q = np.cross(s, e1)
        v = (q @ d) * inv
        t = np.einsum("ij,ij->i", e2, q) * inv
        hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t > 1e-9) & (t <= max_t)
        if hit.any():
            k = np.flatnonzero(hit)[np.argmin(t[hit])]
            best_t[i], best_f[i], best_b[i] = t[k], k, (1 - u[k] - v[k], u[k], v[k])
    return best_t, best_f, best_b


def _rows(sources, n_old):
    r, c, v = [], [], []
    for i, row in enumerate(sources):
        for j, w in row.items():
            r.append(i)
            c.append(j)
            v.append(w)
    return coo_matrix((v, (r, c)), shape=(len(sources), n_old)).tocsr()


def cut(points, faces, path):
    """Open the mesh along a path of vertices joined by edges, returning (points, faces, sparse P)."""
    path = [int(v) for v in path]
    known = {tuple(e) for e in edges(faces).tolist()}
    cuts = {tuple(sorted(pair)) for pair in zip(path, path[1:])}
    missing = sorted(cuts - known)
    if missing:
        raise ValueError(f"cut path steps are not mesh edges: {missing[:4]}")
    faces = np.asarray(faces, np.int64).copy()
    new_faces = faces.copy()
    sources = [{i: 1.0} for i in range(len(points))]
    extra = []
    for v in dict.fromkeys(path):
        fan = np.flatnonzero((faces == v).any(1))
        parent = {f: f for f in fan}

        def root(f):
            while parent[f] != f:
                parent[f] = parent[parent[f]]
                f = parent[f]
            return f

        by_edge = {}
        for f in fan:
            for u in faces[f]:
                if u != v and tuple(sorted((v, int(u)))) not in cuts:
                    by_edge.setdefault(int(u), []).append(f)
        for group in by_edge.values():
            for f in group[1:]:
                parent[root(f)] = root(group[0])
        groups = {}
        for f in fan:
            groups.setdefault(root(f), []).append(f)
        for group in sorted(groups.values(), key=min)[1:]:
            copy = len(points) + len(extra)
            extra.append(v)
            sources.append({v: 1.0})
            for f in group:
                new_faces[f][faces[f] == v] = copy
    out = np.concatenate([points, points[extra]]) if extra else points.copy()
    return out, new_faces, _rows(sources, len(points))


def offset(points, faces, mask, distance_m):
    x = np.asarray(points, float).copy()
    mask = np.asarray(mask, bool)
    distance = np.broadcast_to(np.asarray(distance_m, float), (len(x),))
    x[mask] += distance[mask, None] * vertex_normals(x, faces)[mask]
    return x


# ---------------------------------------------------------------------------
# Render binding (grown along the render graph so bindings never jump slits)
# ---------------------------------------------------------------------------

class Binding:
    """Per render vertex of a primitive: bound sim triangle (-1 if unbound) and barycentrics."""

    def __init__(self, sim_points, sim_faces, triangle, bary):
        self.sim_points, self.sim_faces = sim_points, sim_faces
        self.triangle, self.bary = triangle, bary
        self.tri_path, self.longest = triangle_paths(sim_points, sim_faces)

    def allowed(self, edge_length, a, b):
        return PATH_STRETCH * edge_length + self.longest[a] + self.longest[b]

    def amount(self, kinematic):
        out = np.zeros(len(self.triangle))
        on = self.triangle >= 0
        out[on] = np.einsum("nk,nk->n", self.bary[on], (~kinematic[self.sim_faces[self.triangle[on]]]).astype(float))
        return out


def triangle_paths(points, faces):
    vertex = dijkstra(edge_graph(points, faces), directed=False)
    out = np.full((len(faces), len(faces)), np.inf)
    for i in range(3):
        for j in range(3):
            out = np.minimum(out, vertex[np.ix_(faces[:, i], faces[:, j])])
    side = np.stack([np.linalg.norm(points[faces[:, k]] - points[faces[:, (k + 1) % 3]], axis=1) for k in range(3)], 1)
    return out, side.max(1)


def render_links(positions, faces, take):
    """Edges of the render growth graph between vertices in `take` (triangle edges + sewn attribute splits)."""
    pairs = set()
    keys = [tuple(k) for k in np.round(positions, 7)]
    directed = {}
    for tri in faces:
        for k in range(3):
            u, v = int(tri[k]), int(tri[(k + 1) % 3])
            if take[u] and take[v]:
                pairs.add((min(u, v), max(u, v)))
                directed.setdefault((keys[u], keys[v]), []).append((u, v))
    for (ku, kv), rows in directed.items():
        for u, v in rows:
            for v2, u2 in directed.get((kv, ku), []):
                for a, b in ((u, u2), (v, v2)):
                    if a != b:
                        pairs.add((min(a, b), max(a, b)))
    return np.array(sorted(pairs), np.int64).reshape(-1, 2)


def grow(positions, faces, take, sim_points, sim_faces, kinematic):
    """Grow a Binding of one primitive's labelled render vertices onto a piece's sim mesh."""
    positions = np.asarray(positions, float)
    triangle = np.full(len(positions), -1)
    bary = np.zeros((len(positions), 3))
    binding = Binding(sim_points, sim_faces, triangle, bary)
    links = render_links(positions, faces, take)
    near = [[] for _ in positions]
    for a, b in links:
        near[a].append(b)
        near[b].append(a)
    tri = sim_points[sim_faces]
    pinned = np.flatnonzero(kinematic)
    tree = cKDTree(sim_points[pinned]) if len(pinned) else cKDTree(sim_points)
    gap = tree.query(positions)[0]

    def place(v, candidates):
        q, b = _closest_on_triangles(np.repeat(positions[v][None], len(candidates), 0), tri[candidates, 0],
                                     tri[candidates, 1], tri[candidates, 2])
        k = int(np.argmin(np.linalg.norm(q - positions[v], axis=1)))
        triangle[v], bary[v] = candidates[k], b[k]

    everyone = np.arange(len(sim_faces))
    remaining = set(np.flatnonzero(take).tolist())
    while remaining:
        component, queue = {min(remaining)}, deque([min(remaining)])
        while queue:
            u = queue.popleft()
            for v in near[u]:
                if v not in component:
                    component.add(v)
                    queue.append(v)
        seed = min(component, key=lambda v: (gap[v], v))
        remaining -= component
        place(seed, everyone)
        queue = deque([seed])
        while queue:
            u = queue.popleft()
            for v in near[u]:
                if triangle[v] >= 0:
                    continue
                length = np.linalg.norm(positions[v] - positions[u])
                limit = binding.allowed(length, triangle[u], everyone)
                place(v, np.flatnonzero(binding.tri_path[triangle[u]] <= limit))
                queue.append(v)
    return binding


def torn(binding, positions, faces, take):
    links = render_links(positions, faces, take)
    if not len(links):
        return links, np.zeros(0, float)
    a, b = binding.triangle[links[:, 0]], binding.triangle[links[:, 1]]
    length = np.linalg.norm(positions[links[:, 0]] - positions[links[:, 1]], axis=1)
    excess = binding.tri_path[a, b] - binding.allowed(length, a, b)
    bad = excess > 1e-9
    return links[bad], excess[bad]


def seam_breaks(binding, must, kinematic):
    amount = binding.amount(kinematic)
    bad = np.flatnonzero(np.asarray(must, bool) & (binding.triangle >= 0) & (amount > 0))
    return bad, amount[bad]


def pack(v0, v1, v2, w0, w1, w2, amount=1.0):
    """Pack one `_GARMENT` u16x4 row: three 1-based 11-bit sim vertex ids and three 10-bit weights."""
    if not (0 <= v0 <= 2047 and 0 <= v1 <= 2047 and 0 <= v2 <= 2047):
        raise ValueError("sim vertex id exceeds the 11-bit render palette (2047)")
    total = int(round(float(np.clip(amount, 0.0, 1.0)) * 1023.0))
    ws = np.maximum(np.array([w0, w1, w2], float), 0.0)
    if total <= 0 or ws.sum() <= 1e-12:
        return (0, 0, 0, 0)
    raw = ws / ws.sum() * total
    q = np.floor(raw).astype(int)
    for k in np.argsort(-(raw - q))[:total - int(q.sum())]:
        q[k] += 1
    v0, v1, v2 = (v if w else 0 for v, w in zip((v0, v1, v2), q))
    lo = (v0 & 0x7FF) | ((v1 & 0x7FF) << 11) | ((int(q[0]) & 0x3FF) << 22)
    hi = (v2 & 0x7FF) | ((int(q[1]) & 0x3FF) << 11) | ((int(q[2]) & 0x3FF) << 21) | (1 << 31)
    return (lo & 0xFFFF, (lo >> 16) & 0xFFFF, hi & 0xFFFF, (hi >> 16) & 0xFFFF)
