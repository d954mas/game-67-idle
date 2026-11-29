"""Complete closed body surface: backstop curvature maps, reach queries, seat gaps, and layer hits."""
import math

import numpy as np
from scipy.sparse import coo_matrix, csr_matrix
from scipy.sparse.csgraph import connected_components, dijkstra
from scipy.spatial import cKDTree

from . import host as H
from . import mesh as M

# Below a micron a violation is float32 storage precision, not content.
RESOLUTION = 1e-6
ON_BODY_M = 1e-4

FIT_CONDITION = 1e-3
DESIGN_CONDITION = 0.2
FIT_MIN_VERTICES = 6
FIT_NORMAL_COS = 0.7


class BodySurface:
    """Body triangles welded across attribute seams so geodesic curvature patches cross UV/normal splits."""

    def __init__(self, vertices, faces, normals):
        self.vertices, self.faces, self.normals = (np.asarray(vertices, float), np.asarray(faces), np.asarray(normals, float))
        _, first, weld = np.unique(np.round(self.vertices, 6), axis=0, return_index=True, return_inverse=True)
        weld = weld.ravel()
        self.points = self.vertices[first]
        self.welded = weld[self.faces]
        edges = np.unique(np.sort(np.concatenate([self.welded[:, [0, 1]], self.welded[:, [1, 2]],
                                                  self.welded[:, [2, 0]]]), axis=1), axis=0)
        edges = edges[edges[:, 0] != edges[:, 1]]
        length = np.linalg.norm(self.points[edges[:, 0]] - self.points[edges[:, 1]], axis=1)
        n = len(self.points)
        self.graph = csr_matrix((np.r_[length, length], (np.r_[edges[:, 0], edges[:, 1]], np.r_[edges[:, 1], edges[:, 0]])),
                                shape=(n, n))
        acc = np.zeros_like(self.points)
        np.add.at(acc, weld, self.normals)
        self.point_normals = acc / np.maximum(np.linalg.norm(acc, axis=1, keepdims=True), 1e-12)

    def radius(self, face, point, normal):
        """1 / max principal curvature of the local shape operator behind point; +inf if flat/concave, None if unfit."""
        seeds = self.welded[face]
        offset = np.linalg.norm(self.points[seeds] - point, axis=1)
        u = np.cross(normal, [1.0, 0.0, 0.0] if abs(normal[0]) < 0.9 else [0.0, 1.0, 0.0])
        u /= np.linalg.norm(u)
        v = np.cross(normal, u)
        limit = 2 * offset.max() + 1e-3
        while True:
            reach = dijkstra(self.graph, indices=seeds, limit=limit)
            geodesic = (reach + offset[:, None]).min(0)
            near = np.flatnonzero(np.isfinite(geodesic) & (self.point_normals @ normal > FIT_NORMAL_COS))
            near = near[np.argsort(geodesic[near], kind="stable")]
            rel, turn = self.points[near] - point, self.point_normals[near]
            x, y = rel @ u, rel @ v
            zero = np.zeros(len(x))
            design = np.stack([np.column_stack([x, y, zero]), np.column_stack([zero, x, y])], axis=1)
            target = np.column_stack([turn @ u, turn @ v])
            for n in range(FIT_MIN_VERTICES, len(x) + 1):
                rows = design[:n].reshape(-1, 3)
                span = max(float(np.abs(rows).max()), 1e-12)
                singular = np.linalg.svd(rows / span, compute_uv=False)
                if singular[-1] > DESIGN_CONDITION * singular[0]:
                    s11, s12, s22 = np.linalg.lstsq(rows, target[:n].reshape(-1), rcond=None)[0]
                    curvature = np.linalg.eigvalsh([[s11, s12], [s12, s22]]).max()
                    return 1.0 / curvature if curvature * span > FIT_CONDITION else math.inf
            if limit > 1.0 or len(near) == len(self.points):
                return math.inf if len(near) >= FIT_MIN_VERTICES and int(np.isfinite(geodesic).sum()) <= 64 else None
            limit *= 2


class Body:
    """A closed, outward-facing skinned body surface: points, faces, vertex normals, and dense skin weights."""

    def __init__(self, points, faces, normals, weights, joints):
        self.points, self.faces = np.asarray(points, float), np.asarray(faces, np.int64)
        self.normals = np.asarray(normals, float)
        self.weights, self.joints = np.asarray(weights, float), list(joints)
        self.surface = BodySurface(self.points, self.faces, self.normals)
        self._bvh = None

    def close(self):
        if getattr(self, "_bvh", None) is not None:
            self._bvh.close()
            self._bvh = None

    def __del__(self):
        self.close()

    def closest(self, points):
        """Per point: (face, barycentrics, distance, closest point, interpolated unit normal)."""
        if self._bvh is None:
            self._bvh = H.MeshBvh(self.points, self.faces)
        face, bary, distance = self._bvh.closest_surface(points)
        point = np.einsum("nk,nkj->nj", bary, self.points[self.faces[face]])
        normal = np.einsum("nk,nkj->nj", bary, self.normals[self.faces[face]])
        normal /= np.maximum(np.linalg.norm(normal, axis=1, keepdims=True), 1e-12)
        return face, bary, distance, point, normal

    def radius(self, face, point, normal):
        return self.surface.radius(face, point, normal)


def backstop(points, faces, pins, body, thickness):
    """Body direction b, backstop distance d, radius R (0 on pins/unfit, +inf flat), and unfit mask."""
    points, pins = np.asarray(points, float), np.asarray(pins, bool)
    direction, (face, closest, normal, signed) = _directions(points, faces, body)
    d = np.maximum(np.maximum(signed, 0) - thickness, 0)
    R = np.zeros(len(points))
    unfit = np.zeros(len(points), bool)
    for i in np.flatnonzero(~pins):
        found = body.radius(face[i], closest[i], normal[i])
        if found is None:
            unfit[i] = True
        else:
            R[i] = found
    return direction, d, R, unfit


def directions(points, faces, body):
    return _directions(np.asarray(points, float), faces, body)[0]


def _directions(points, faces, body):
    face, _, distance, closest, normal = body.closest(points)
    signed = np.einsum("nj,nj->n", points - closest, normal)
    toward = (closest - points) / np.maximum(distance, 1e-12)[:, None]
    direction = np.where(((signed > ON_BODY_M) & (distance > ON_BODY_M))[:, None], toward, -normal)
    return smooth_directions(direction, faces), (face, closest, normal, signed)


def smooth_directions(dirs, faces, iterations=4):
    n = len(dirs)
    near = [set() for _ in range(n)]
    for a, b, c in np.asarray(faces):
        near[a] |= {b, c}
        near[b] |= {a, c}
        near[c] |= {a, b}
    out = np.asarray(dirs, float).copy()
    for _ in range(iterations):
        mean = np.array([out[list(k)].mean(0) if k else out[i] for i, k in enumerate(near)])
        out = 0.5 * out + 0.5 * mean
        out /= np.maximum(np.linalg.norm(out, axis=1, keepdims=True), 1e-12)
    return out


def winding(points, triangles):
    return H.winding(points, triangles)


def reach_violation(points, vertices, faces, r, thickness):
    """Per-point reach violation (> 0 fails) against a closed body: pin inside body, or free ref deeper than r - t."""
    return H.reach_violation(points, vertices, faces, r, thickness)


def _segments_cross(p, q, a, b, c):
    d = q - p
    e1, e2 = b - a, c - a
    h = np.cross(d, e2)
    det = np.einsum("ij,ij->i", e1, h)
    scale = np.linalg.norm(e1, axis=1) * np.linalg.norm(e2, axis=1) * np.linalg.norm(d, axis=1)
    ok = np.abs(det) > 1e-12 * np.maximum(scale, 1e-300)
    inv = np.where(ok, 1 / np.where(ok, det, 1), 0)
    s = p - a
    u = np.einsum("ij,ij->i", s, h) * inv
    k = np.cross(s, e1)
    v = np.einsum("ij,ij->i", d, k) * inv
    t = np.einsum("ij,ij->i", e2, k) * inv
    eps = 1e-9
    return ok & (u > eps) & (v > eps) & (u + v < 1 - eps) & (t > eps) & (t < 1 - eps)


def prove(points, faces):
    """Verify a body mesh is closed, manifold, consistently outward-facing, and self-intersection-free per part."""
    points = np.asarray(points, float)
    _, node = np.unique(points, axis=0, return_inverse=True)
    node = node.ravel()
    tri = node[np.asarray(faces, np.int64)]
    failures = []
    degenerate = (tri[:, 0] == tri[:, 1]) | (tri[:, 1] == tri[:, 2]) | (tri[:, 2] == tri[:, 0])
    if degenerate.any():
        failures.append(f"{int(degenerate.sum())} triangles with a repeated corner")
        tri = tri[~degenerate]
    position = np.zeros((node.max() + 1, 3))
    position[node] = points
    directed = np.concatenate([tri[:, [0, 1]], tri[:, [1, 2]], tri[:, [2, 0]]])
    owner = np.tile(np.arange(len(tri)), 3)
    key = np.sort(directed, axis=1)
    edges, inverse, count = np.unique(key, axis=0, return_inverse=True, return_counts=True)
    inverse = inverse.ravel()
    if (count > 2).any():
        failures.append(f"{int((count > 2).sum())} edges shared by more than two triangles")
    forward = (directed[:, 0] < directed[:, 1]).astype(int)
    same = np.bincount(inverse, weights=forward, minlength=len(edges))
    flipped = (count == 2) & (same != 1)
    if flipped.any():
        failures.append(f"{int(flipped.sum())} edges walked the same way by both triangles (orientation flips)")
    pairs = np.flatnonzero(count == 2)
    sides = np.argsort(inverse, kind="stable")
    start = np.r_[0, np.cumsum(count)[:-1]]
    a_face, b_face = owner[sides[start[pairs]]], owner[sides[start[pairs] + 1]]
    graph = coo_matrix((np.ones(len(pairs)), (a_face, b_face)), shape=(len(tri), len(tri)))
    _, part = connected_components(graph, directed=False)
    open_parts = np.unique(part[owner[np.isin(inverse, np.flatnonzero(count == 1))]])
    if len(open_parts):
        failures.append(f"{len(open_parts)} parts with open edges ({int((count == 1).sum())} open edges)")
    corners = position[tri]
    volume = np.bincount(part, weights=np.einsum("ij,ij->i", corners[:, 0], np.cross(corners[:, 1], corners[:, 2])) / 6)
    inverted = np.setdiff1d(np.flatnonzero(volume <= 0), open_parts)
    if len(inverted):
        failures.append(f"{len(inverted)} closed parts enclose a negative volume (they face in)")
    centre = corners.mean(1)
    reach = np.linalg.norm(corners - centre[:, None], axis=2).max(1)
    tree = cKDTree(centre)
    near = tree.query_ball_point(centre, reach + reach.max())
    i = np.repeat(np.arange(len(tri)), [len(n) for n in near])
    j = np.concatenate([np.asarray(n, np.int64) for n in near]) if len(near) else np.zeros(0, np.int64)
    keep = (j > i) & (part[i] == part[j])
    i, j = i[keep], j[keep]
    keep = np.linalg.norm(centre[i] - centre[j], axis=1) <= reach[i] + reach[j]
    i, j = i[keep], j[keep]
    shared = (tri[i][:, :, None] == tri[j][:, None, :]).any(2).sum(1)
    i, j = i[shared < 2], j[shared < 2]
    crossing = np.zeros(len(i), bool)
    for s in range(0, len(i), 200000):
        a, b = corners[i[s:s + 200000]], corners[j[s:s + 200000]]
        hit = np.zeros(len(a), bool)
        for x, y in ((a, b), (b, a)):
            for k in range(3):
                hit |= _segments_cross(x[:, k], x[:, (k + 1) % 3], y[:, 0], y[:, 1], y[:, 2])
        crossing[s:s + 200000] = hit
    if crossing.any():
        failures.append(f"{int(crossing.sum())} pairs of triangles of one part cross each other")
    return failures


def signed_distance(points, vertices, faces, inside=None):
    """Signed distance to a closed body surface (negative inside)."""
    points = np.asarray(points, float).reshape(-1, 3)
    if inside is None:
        inside = H.inside_closed(points, vertices, faces)
    _, _, distance = H.closest_surface(points, vertices, faces)
    return np.where(inside, -distance, distance)


def seat_gap(body, sc, fabrics):
    """Per body vertex the double-thickness gap a seat must leave under cloth-covered skin (NaN where uncovered)."""
    points, normals = np.asarray(body.points, float), np.asarray(body.normals, float)
    out = np.full(len(points), np.nan)
    for p in sc.pieces:
        hit = M.ray_hits(points, normals, p.points.astype(float), p.faces)[0]
        covered = np.isfinite(hit)
        out[covered] = np.fmax(out[covered], 2 * float(fabrics[p.id]["thickness"]))
    return out


def layer_hits(outer, inner, body_points, body_faces):
    """Where each outer vertex's body direction meets the inner mesh at rest before the body: (t, face, bary)."""
    reach = H.closest_surface(outer.points.astype(float), body_points, body_faces)[2]
    t, f, b = np.full(len(outer.points), np.inf), np.full(len(outer.points), -1), np.zeros((len(outer.points), 3))
    for v in range(len(outer.points)):
        hit = M.ray_hits(outer.points[v:v + 1].astype(float), outer.b[v:v + 1].astype(float),
                         inner.points.astype(float), inner.faces, reach[v])
        t[v], f[v], b[v] = hit[0][0], hit[1][0], hit[2][0]
    return t, f, b
