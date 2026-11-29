"""Write and read the version-6 garment asset blob laid out in include/garment/garment.h.

The writer validates every cooked value and prebakes stretch slices, bend hinges with rest_geom,
curvature backstops (d, k), and rest-frame inverse quaternions; the C runtime views the blob in
place with zero heap allocations.
"""
import math
import struct

import numpy as np

MAGIC = int.from_bytes(b"GRMT", "little")
VERSION = 6
ALIGN = 16
# 64-byte GarmentBlobHeader: magic, version, header_size, size, id_off, 6 x uint16 counts/pad, 9 x uint32 offsets/reserved
HEADER = struct.Struct("<IHHIIHHHHHHIIIIIIIII")
assert HEADER.size == 64
VERTICES_MAX, EDGES_MAX = 512, 1536
PIECES_MAX, BONES_MAX, SHAPES_MAX, CORRECTIVES_MAX = 8, 160, 64, 16
ARC_SIDE_MIN = 0.1
MAX_DISTANCE_MAX = 1.0
PI32 = np.float32(math.pi)
INT32 = (-2 ** 31, 2 ** 31 - 1)
UINT16, UINT8 = (0, 0xFFFF), (0, 0xFF)

MATERIAL_FIELDS = ("density", "stretch", "bend", "drag", "thickness", "iterations", "max_edge_strain",
                   "aero_drag", "weft_stretch_scale", "diag_stretch_scale", "weft_bend_scale",
                   "weft_max_strain", "friction", "compression_limit")
INTEGER_FIELDS = {"iterations"}


def _record(fields, size):
    names, formats, offsets = zip(*fields)
    return np.dtype({"names": list(names), "formats": list(formats), "offsets": list(offsets), "itemsize": size})


MATERIAL = _record([(n, "<i4" if n in INTEGER_FIELDS else "<f4", 4 * i) for i, n in enumerate(MATERIAL_FIELDS)], 56)
PIECE = _record([
    ("id_off", "<u4", 0),
    ("vertices", "<u2", 4), ("kinematic_count", "<u2", 6),
    ("faces", "<u2", 8), ("edges", "<u2", 10),
    ("warp_edges", "<u2", 12), ("weft_edges", "<u2", 14),
    ("hinges", "<u2", 16), ("warp_hinges", "<u2", 18),
    ("linear_inertia", "<f4", 20), ("angular_inertia", "<f4", 24),
    ("material", MATERIAL, 28),
    ("rest_off", "<u4", 84), ("inv_area_off", "<u4", 88), ("faces_off", "<u4", 92),
    ("edges_off", "<u4", 96), ("hinges_off", "<u4", 100), ("tethers_off", "<u4", 104),
    ("max_distance_off", "<u4", 108), ("backstop_off", "<u4", 112), ("basis_off", "<u4", 116),
    ("skin_off", "<u4", 120), ("direction_off", "<u4", 124), ("corrective_off", "<u4", 128),
], 132)
INVERSE_BIND = np.dtype(("<f4", (12,)))
SPHERE = _record([("bone", "<u2", 0), ("center", ("<f4", (3,)), 4), ("radius", "<f4", 16)], 20)
CONE = _record([("a", "u1", 0), ("b", "u1", 1)], 2)
REST = np.dtype(("<f4", (3,)))
FACE = np.dtype(("<u2", (3,)))
STRETCH_EDGE = _record([("a", "<u2", 0), ("b", "<u2", 2), ("length", "<f4", 4)], 8)
BEND_HINGE = _record([("a", "<u2", 0), ("b", "<u2", 2), ("c", "<u2", 4), ("d", "<u2", 6),
                      ("rest_angle", "<f4", 8), ("rest_geom", "<f4", 12)], 16)
TETHER = _record([("pin", "<i4", 0), ("max_length", "<f4", 4)], 8)
SKIN = _record([("bone", ("<u2", (4,)), 0), ("weight", ("<f4", (4,)), 8)], 24)
BACKSTOP = _record([("d", "<f4", 0), ("k", "<f4", 4)], 8)
REST_BASIS = _record([("q0_inv", ("<f4", (4,)), 0), ("ref_neighbor", "<u2", 16), ("pad", "<u2", 18)], 20)
CORRECTIVE = _record([("delta", ("<f4", (3,)), 0), ("direction", ("<f4", (3,)), 12), ("backstop", BACKSTOP, 24)], 32)


def single(values):
    """Single precision through 10-significant-digit decimal rounding for deterministic blobs."""
    array = np.asarray(values, dtype=np.float64)
    rounded = np.fromiter((float(f"{v:.9e}") for v in array.ravel()), np.float64, array.size)
    return rounded.reshape(array.shape).astype(np.float32)


def backstop_to_k(values):
    """Convert authored (d, R) pairs (R=0 off, R=+inf plane, R>0 sphere) to wire (d, k) (k<0 off, k=0 plane, k=1/R)."""
    arr = np.asarray(values, dtype=np.float64).reshape(-1, 2)
    d = single(arr[:, 0])
    r = arr[:, 1]
    k = np.where(r <= 0.0, -1.0, np.where(np.isinf(r), 0.0, 1.0 / np.where(r > 0.0, r, 1.0)))
    return np.column_stack([d, single(k)]).astype(np.float32)


def backstop_to_R(values):
    """Inverse of backstop_to_k: wire (d, k) -> authored (d, R)."""
    arr = np.asarray(values, dtype=np.float64).reshape(-1, 2)
    k = arr[:, 1]
    r = np.where(k < 0.0, 0.0, np.where(k == 0.0, np.inf, 1.0 / np.where(k > 0.0, k, 1.0)))
    return np.column_stack([arr[:, 0], r])


def _mat3_to_quat(m):
    trace = float(m[0, 0] + m[1, 1] + m[2, 2])
    if trace > 0.0:
        s = 2.0 * math.sqrt(trace + 1.0)
        q = np.array([(m[2, 1] - m[1, 2]) / s, (m[0, 2] - m[2, 0]) / s, (m[1, 0] - m[0, 1]) / s, 0.25 * s])
    else:
        i = int(np.argmax([m[0, 0], m[1, 1], m[2, 2]]))
        j, k = (i + 1) % 3, (i + 2) % 3
        s = 2.0 * math.sqrt(max(0.0, 1.0 + m[i, i] - m[j, j] - m[k, k]))
        q = np.zeros(4)
        q[3] = (m[k, j] - m[j, k]) / s
        q[i], q[j], q[k] = 0.25 * s, (m[j, i] + m[i, j]) / s, (m[k, i] + m[i, k]) / s
    n = float(np.linalg.norm(q))
    return q / n if n > 1e-12 else np.array([0.0, 0.0, 0.0, 1.0])


def build_rest_basis(points, faces, stretch_edges=None, warp_edges=0):
    """Prebake ClothRestBasis (q0_inv, ref_neighbor) matching the runtime orthonormal vertex frame."""
    pts = np.asarray(points, dtype=np.float64).reshape(-1, 3)
    tris = np.asarray(faces, dtype=np.int64).reshape(-1, 3)
    n = len(pts)
    fn = np.cross(pts[tris[:, 1]] - pts[tris[:, 0]], pts[tris[:, 2]] - pts[tris[:, 0]])
    normals = np.zeros_like(pts)
    for k in range(3):
        np.add.at(normals, tris[:, k], fn)
    best_nb = np.full(n, -1, np.int64)
    best_score = np.full(n, -1.0, np.float64)
    if stretch_edges is not None and len(stretch_edges) > 0:
        for idx, e in enumerate(stretch_edges):
            a, b, length = int(e["a"]), int(e["b"]), float(e["length"])
            score = (10.0 if idx < warp_edges else 0.0) + length
            if score > best_score[a]:
                best_score[a], best_nb[a] = score, b
            if score > best_score[b]:
                best_score[b], best_nb[b] = score, a
    else:
        for a, b, c in tris:
            for u, v in ((int(a), int(b)), (int(b), int(c)), (int(c), int(a))):
                length = float(np.linalg.norm(pts[v] - pts[u]))
                if length > best_score[u]:
                    best_score[u], best_nb[u] = length, v
                if length > best_score[v]:
                    best_score[v], best_nb[v] = length, u
    out = np.zeros(n, REST_BASIS)
    for i in range(n):
        nb = int(best_nb[i])
        if nb < 0:
            raise ValueError(f"vertex {i} has no adjacent neighbor for rest basis")
        nv = normals[i].copy()
        nlen = float(np.linalg.norm(nv))
        nv = nv / nlen if nlen > 1e-8 else np.array([0.0, 0.0, 1.0])
        edge = pts[nb] - pts[i]
        tv = edge - float(np.dot(edge, nv)) * nv
        tlen = float(np.linalg.norm(tv))
        if tlen > 1e-8:
            tv /= tlen
        else:
            ref = np.array([0.0, 1.0, 0.0]) if abs(nv[0]) > 0.9 else np.array([1.0, 0.0, 0.0])
            tv = np.cross(nv, ref)
            tlen = float(np.linalg.norm(tv))
            tv = tv / tlen if tlen > 1e-8 else np.array([1.0, 0.0, 0.0])
        bv = np.cross(nv, tv)
        blen = float(np.linalg.norm(bv))
        if blen > 1e-8:
            bv /= blen
        else:
            ref = np.array([0.0, 1.0, 0.0]) if abs(nv[0]) > 0.9 else np.array([1.0, 0.0, 0.0])
            tv = np.cross(nv, ref)
            tv /= max(float(np.linalg.norm(tv)), 1e-12)
            bv = np.cross(nv, tv)
            bv /= max(float(np.linalg.norm(bv)), 1e-12)
        q0 = _mat3_to_quat(np.column_stack([tv, bv, nv]))
        out["q0_inv"][i] = single([-q0[0], -q0[1], -q0[2], q0[3]])
        out["ref_neighbor"][i] = nb
    return out


class _Check:
    def __init__(self, where):
        self.where = where

    def __call__(self, ok, field, problem):
        if not ok:
            raise ValueError(f"{self.where}: {field} {problem}")

    def each(self, ok, field, problem):
        bad = np.flatnonzero(~np.asarray(ok).reshape(len(ok), -1).all(axis=1)) if len(ok) else []
        self(len(bad) == 0, f"{field}[{bad[0] if len(bad) else 0}]", problem)

    def number(self, value, field, low, high=math.inf, low_open=False):
        ok = np.isfinite(value) and (value > low if low_open else value >= low) and value <= high
        bound = f"({low}" if low_open else f"[{low}"
        self(ok, field, f"must be finite in {bound}, {high}]: {value}")

    def integers(self, values, field, bounds):
        array = np.asarray(values)
        self(array.dtype.kind in "iu", field, f"must be integers, got {array.dtype}")
        self.each((array >= bounds[0]) & (array <= bounds[1]), field, f"must be in [{bounds[0]}, {bounds[1]}]")
        return array.astype(np.int64)


class _Strings:
    def __init__(self):
        self.data, self.offsets = bytearray(), {}

    def add(self, text, check, field):
        check(isinstance(text, str) and text and "\0" not in text, field, "must be a non-empty string without NUL")
        if text not in self.offsets:
            self.offsets[text] = len(self.data)
            self.data += text.encode("utf-8") + b"\0"
        return self.offsets[text]


def _material(check, material):
    unknown = set(material).difference(MATERIAL_FIELDS)
    check(not unknown, "material", f"has unknown fields {sorted(unknown)}")
    record = np.zeros((), MATERIAL)
    for name in MATERIAL_FIELDS:
        value = material.get(name, 0)
        field = f"material.{name}"
        if name in INTEGER_FIELDS:
            check(isinstance(value, (int, np.integer)) and not isinstance(value, bool), field, "must be an integer")
            check(INT32[0] <= value <= INT32[1], field, f"must be in [{INT32[0]}, {INT32[1]}]")
            record[name] = value
        else:
            check(isinstance(value, (int, float, np.integer, np.floating)) and not isinstance(value, bool), field,
                  "must be a number")
            record[name] = single(value)
    check.number(record["density"], "material.density", 0, low_open=True)
    check(int(record["iterations"]) >= 1, "material.iterations", "must be at least 1")
    highs = {"compression_limit": 0.5}
    for name in MATERIAL_FIELDS[1:]:
        if name not in INTEGER_FIELDS:
            check.number(record[name], f"material.{name}", 0, np.float32(highs.get(name, math.inf)))
    return record


def _rest_geom(rest, a, b, c, d):
    e = rest[b] - rest[a]
    edge2 = float(np.dot(e, e))
    if edge2 <= 1e-12:
        return 0.15
    n1 = np.cross(e, rest[c] - rest[a])
    n2 = np.cross(rest[d] - rest[a], e)
    g = (float(np.linalg.norm(n1)) + float(np.linalg.norm(n2))) / (6.0 * edge2)
    return float(max(0.15, min(2.0, g)))


def _mesh(check, mesh, records):
    rest = single(mesh["rest"])
    n = len(rest)
    check(rest.shape == (n, 3) and 3 <= n <= VERTICES_MAX, "mesh.rest", f"needs 3 to {VERTICES_MAX} points, got {rest.shape}")
    check.each(np.isfinite(rest), "mesh.rest", "must be finite")
    r = single(mesh["max_distance"])
    check(r.shape == (n,), "mesh.max_distance", "needs one value per vertex")
    check.each(np.isfinite(r) & (r >= 0) & (r <= MAX_DISTANCE_MAX), "mesh.max_distance",
               f"must be finite in [0, {MAX_DISTANCE_MAX}] m")
    kin = int(np.count_nonzero(r == 0))
    check(bool(np.all(r[:kin] == 0) and np.all(r[kin:] > 0)), "mesh.max_distance",
          "kinematic vertices (r == 0) must form a contiguous prefix [0..kinematic_count)")
    inv = single(mesh["inv_area"]).copy()
    check(inv.shape == (n,), "mesh.inv_area", "needs one value per vertex")
    check.each(np.isfinite(inv[kin:]) & (inv[kin:] > 0), "mesh.inv_area", "must be finite and positive on free vertices")
    check.each(np.isfinite(inv[:kin]) & (inv[:kin] >= 0), "mesh.inv_area", "must be finite and non-negative on pins")
    inv[:kin] = np.float32(0.0)
    source = list(mesh["edges"])
    check(3 <= len(source) <= EDGES_MAX, "mesh.edges", f"needs 3 to {EDGES_MAX} edges, got {len(source)}")
    ea = check.integers([e[0] for e in source], "mesh.edges.a", INT32)
    eb = check.integers([e[1] for e in source], "mesh.edges.b", INT32)
    ec = check.integers([e[2] for e in source], "mesh.edges.c", INT32)
    ed = check.integers([e[3] for e in source], "mesh.edges.d", INT32)
    elength = single([e[4] for e in source])
    eangle = single([e[5] for e in source])
    ekind = check.integers([e[6] for e in source], "mesh.edges.kind", UINT8)
    check.each((ekind >= 0) & (ekind <= 2), "mesh.edges.kind", "must be warp, weft or diagonal (0..2)")
    distinct = ((ea != eb) & (ea != ec) & (eb != ec) & (ea != ed) & (eb != ed) & (ec != ed))
    check.each((ea >= 0) & (ea < n) & (eb >= 0) & (eb < n) & (ec >= 0) & (ec < n) & (ed >= -1) & (ed < n) & distinct,
               "mesh.edges", "must name distinct vertices; d is -1 on a boundary")
    check.each(np.isfinite(elength) & (elength > 0), "mesh.edges.length", "must be finite and positive")
    check.each(np.isfinite(eangle) & (np.abs(eangle) <= PI32), "mesh.edges.angle", "must be finite in [-pi, pi]")
    # Pack stretch edges into [WARP | WEFT | DIAG] and interior hinges into [WARP | OTHER].
    order_e = np.concatenate([np.flatnonzero(ekind == 0), np.flatnonzero(ekind == 1), np.flatnonzero(ekind == 2)])
    warp_edges = int(np.count_nonzero(ekind == 0))
    weft_edges = int(np.count_nonzero(ekind == 1))
    stretch = np.zeros(len(source), STRETCH_EDGE)
    stretch["a"], stretch["b"], stretch["length"] = ea[order_e], eb[order_e], elength[order_e]
    rest64 = rest.astype(np.float64)
    interior = ed >= 0
    order_h = np.concatenate([np.flatnonzero(interior & (ekind == 0)), np.flatnonzero(interior & (ekind != 0))])
    warp_hinges = int(np.count_nonzero(interior & (ekind == 0)))
    hinges = np.zeros(len(order_h), BEND_HINGE)
    if len(order_h):
        hinges["a"], hinges["b"] = ea[order_h], eb[order_h]
        hinges["c"], hinges["d"] = ec[order_h], ed[order_h]
        hinges["rest_angle"] = eangle[order_h]
        hinges["rest_geom"] = single([_rest_geom(rest64, int(ea[i]), int(eb[i]), int(ec[i]), int(ed[i])) for i in order_h])
    faces = check.integers(mesh["faces"], "mesh.faces", UINT16).reshape(-1, 3)
    check(1 <= len(faces) <= 2 * len(source) // 3, "mesh.faces", f"needs 1 to {2 * len(source) // 3} triangles")
    check.each(((faces >= 0) & (faces < n)).all(axis=1) & (faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) &
               (faces[:, 2] != faces[:, 0]), "mesh.faces", "must name three distinct vertices")
    raw_bs = np.asarray(mesh["backstop"], dtype=np.float64)
    check(raw_bs.shape == (n, 2), "mesh.backstop", "needs (d, R) per vertex")
    check.each(np.isfinite(raw_bs[:, 0]) & (raw_bs[:, 0] >= 0) & (raw_bs[:, 1] >= 0) & ~np.isnan(raw_bs[:, 1]),
               "mesh.backstop", "needs a finite non-negative d and R >= 0 (+inf is the plane form)")
    dk = backstop_to_k(raw_bs)
    check.each(np.isfinite(dk[:, 1]), "mesh.backstop", "curvature 1/R must stay finite in float32")
    backstop = np.zeros(n, BACKSTOP)
    backstop["d"], backstop["k"] = dk[:, 0], dk[:, 1]
    basis = build_rest_basis(rest64, faces, stretch, warp_edges)
    records.update(rest=rest, inv_area=inv, faces=faces.astype("<u2"), edges=stretch, hinges=hinges,
                   max_distance=r, backstop=backstop, basis=basis, kinematic_count=kin,
                   warp_edges=warp_edges, weft_edges=weft_edges, warp_hinges=warp_hinges)
    if mesh.get("tethers") is not None:
        tsrc = list(mesh["tethers"])
        check(len(tsrc) == n, "mesh.tethers", "needs one tether per vertex")
        tethers = np.zeros(n, TETHER)
        tethers["pin"] = check.integers([t[0] for t in tsrc], "mesh.tethers.pin", INT32)
        tethers["max_length"] = single([t[1] for t in tsrc])
        pin = tethers["pin"]
        check.each((pin >= -1) & (pin < n), "mesh.tethers.pin", "must name a vertex or be -1")
        check.each((pin < 0) | (r[np.maximum(pin, 0)] == 0), "mesh.tethers.pin", "must name a kinematic vertex")
        check.each(np.isfinite(tethers["max_length"]) & (tethers["max_length"] >= 0), "mesh.tethers.max_length",
                   "must be finite and non-negative")
        records["tethers"] = tethers
    return n


def _correctives(check, shapes, count, n, kinematic, direction, backstop):
    if shapes is None or count == 0:
        check(shapes is None or not np.size(shapes), "correctives", "need corrective names on the outfit")
        return None
    raw = np.asarray(shapes, dtype=np.float64)
    check(raw.shape == (count, n, 8), "correctives", f"need shape {(count, n, 8)} (delta, direction, d, R), got {raw.shape}")
    out = np.zeros((count, n), CORRECTIVE)
    for k in range(count):
        delta = single(raw[k, :, :3])
        turn = single(raw[k, :, 3:6])
        key_bs = raw[k, :, 6:]
        field = f"correctives[{k}]"
        check.each(np.isfinite(delta) & np.isfinite(turn), field, "deltas must be finite")
        check.each(np.isfinite(key_bs[:, 0]) & (key_bs[:, 0] >= 0) & (key_bs[:, 1] >= 0) & ~np.isnan(key_bs[:, 1]),
                   f"{field}.backstop", "needs a finite non-negative d and R >= 0 (+inf is the plane form)")
        check.each(~kinematic | ((delta == 0).all(1) & (turn == 0).all(1)), field,
                   "must not move a kinematic vertex (max distance 0)")
        rest = direction.astype(np.float64)
        corrected = rest + turn.astype(np.float64)
        length = np.linalg.norm(corrected, axis=1)
        check.each(np.abs(length - 1) <= 1e-3, f"{field}.direction", "must keep the corrected body direction a unit vector")
        towards = corrected / np.maximum(length, 1e-12)[:, None]
        axis = rest / np.linalg.norm(rest, axis=1)[:, None]
        along = np.einsum("ij,ij->i", towards, axis)
        side = np.linalg.norm(towards - along[:, None] * axis, axis=1)
        check.each((along >= 0) | (side >= ARC_SIDE_MIN), f"{field}.direction",
                   "must not point directly away from the rest body direction (no defined arc toward it)")
        dk = backstop_to_k(key_bs)
        check.each(np.isfinite(dk[:, 1]), f"{field}.backstop", "curvature 1/R must stay finite in float32")
        out[k]["delta"], out[k]["direction"] = delta, turn
        out[k]["backstop"]["d"], out[k]["backstop"]["k"] = dk[:, 0], dk[:, 1]
    if (not out["delta"].any() and not out["direction"].any() and
            (out["backstop"]["d"] == backstop["d"][None]).all() and
            (out["backstop"]["k"] == backstop["k"][None]).all()):
        return None
    return out.reshape(-1)


def _piece(check, piece, strings, bone_count, corrective_count=0):
    records = {}
    n = _mesh(check, piece["mesh"], records)
    source = piece["skin"]
    skin = np.zeros(n, SKIN)
    indices = check.integers(source["bone"], "skin.bone", UINT16).reshape(-1, 4)
    check(indices.shape == (n, 4), "skin.bone", "needs four influences per vertex")
    check.each((indices >= 0) & (indices < bone_count), "skin.bone", "must name an outfit bone")
    skin["bone"] = indices
    weight = single(source["weight"])
    check(weight.shape == (n, 4), "skin.weight", f"needs shape {(n, 4)}")
    check.each(np.isfinite(weight) & (weight >= 0), "skin.weight", "must be finite and non-negative")
    check.each(np.abs(weight.sum(1) - 1) <= 1e-3, "skin.weight", "must sum to 1 within 1e-3")
    skin["weight"] = weight
    records["skin"] = skin
    direction = single(piece["direction"])
    check(direction.shape == (n, 3), "direction", "needs a unit vector per vertex")
    check.each(np.isfinite(direction).all(axis=1) & (np.abs(np.linalg.norm(direction, axis=1) - 1) <= 1e-3),
               "direction", "must be a finite unit vector")
    records["direction"] = direction
    shapes = _correctives(check, piece.get("correctives"), corrective_count, n,
                          records["max_distance"] == 0, direction, records["backstop"])
    if shapes is not None:
        records["correctives"] = shapes
    head = np.zeros((), PIECE)
    head["id_off"] = strings.add(piece["id"], check, "id")
    head["vertices"] = n
    head["kinematic_count"] = records["kinematic_count"]
    head["faces"] = len(records["faces"])
    head["edges"] = len(records["edges"])
    head["warp_edges"] = records["warp_edges"]
    head["weft_edges"] = records["weft_edges"]
    head["hinges"] = len(records["hinges"])
    head["warp_hinges"] = records["warp_hinges"]
    head["linear_inertia"] = single(piece.get("linear_inertia", 0.0))
    head["angular_inertia"] = single(piece.get("angular_inertia", 0.0))
    check.number(head["linear_inertia"], "linear_inertia", 0, 1)
    check.number(head["angular_inertia"], "angular_inertia", 0, 1)
    head["material"] = _material(check, piece["material"])
    records["head"] = head
    return records


def _bones(check, bones, strings):
    check(1 <= len(bones) <= BONES_MAX, "bones", f"needs 1 to {BONES_MAX} bones, got {len(bones)}")
    names = np.zeros(len(bones), "<u4")
    inv_binds = np.zeros((len(bones), 12), "<f4")
    seen = set()
    for i, (name, inverse) in enumerate(bones):
        check(name not in seen, f"bones[{i}].name", f"duplicate bone {name!r}")
        seen.add(name)
        names[i] = strings.add(name, check, f"bones[{i}].name")
        matrix = single(inverse)
        check(matrix.shape == (12,) and np.isfinite(matrix).all(), f"bones[{i}].inverse_bind", "needs 12 finite floats")
        inv_binds[i] = matrix
    return names, inv_binds


def _shapes(check, spheres, cones, bone_count):
    check(len(spheres) <= SHAPES_MAX, "spheres", f"at most {SHAPES_MAX}, got {len(spheres)}")
    check(len(cones) <= SHAPES_MAX, "cones", f"at most {SHAPES_MAX}, got {len(cones)}")
    s = np.zeros(len(spheres), SPHERE)
    if len(spheres):
        s["bone"] = check.integers([item[0] for item in spheres], "spheres.bone", UINT16)
        check.each(s["bone"] < bone_count, "spheres.bone", "must name an outfit bone")
        s["center"] = single([item[1] for item in spheres]).reshape(len(spheres), 3)
        s["radius"] = single([item[2] for item in spheres])
        check.each(np.isfinite(s["center"]).all(axis=1), "spheres.center", "must be finite")
        check.each(np.isfinite(s["radius"]) & (s["radius"] > 0), "spheres.radius", "must be finite and positive")
    c = np.zeros(len(cones), CONE)
    if len(cones):
        c["a"] = check.integers([item[0] for item in cones], "cones.a", UINT8)
        c["b"] = check.integers([item[1] for item in cones], "cones.b", UINT8)
        check.each((c["a"] < len(spheres)) & (c["b"] < len(spheres)) & (c["a"] != c["b"]), "cones",
                   "must name two distinct outfit spheres")
    return s, c


def _corrective_names(check, names, strings):
    names = list(names)
    check(len(names) <= CORRECTIVES_MAX, "correctives", f"at most {CORRECTIVES_MAX}, got {len(names)}")
    offsets = np.zeros(len(names), "<u4")
    seen = set()
    for i, name in enumerate(names):
        check(name not in seen, f"correctives[{i}]", f"duplicate corrective {name!r}")
        seen.add(name)
        offsets[i] = strings.add(name, check, f"correctives[{i}]")
    return offsets


def encode(outfit_id, pieces, bones=(), spheres=(), cones=(), correctives=()):
    """Validate and encode one outfit into a version-6 zero-alloc blob."""
    check = _Check(outfit_id if isinstance(outfit_id, str) and outfit_id else "<outfit>")
    strings = _Strings()
    outfit_offset = strings.add(outfit_id, check, "outfit_id")
    pieces = list(pieces)
    check(len(pieces) <= PIECES_MAX, "pieces", f"at most {PIECES_MAX} pieces, got {len(pieces)}")
    if not pieces:
        check(not bones and not spheres and not cones and not correctives, "outfit",
              "an outfit without cloth carries no bones, shapes or correctives")
        buf = bytearray(HEADER.size)
        pad = (ALIGN - len(buf) % ALIGN) % ALIGN
        buf += bytes(pad)
        str_off = len(buf)
        buf += strings.data
        buf += bytes((ALIGN - len(buf) % ALIGN) % ALIGN)
        HEADER.pack_into(buf, 0, MAGIC, VERSION, HEADER.size, len(buf), outfit_offset,
                         0, 0, 0, 0, 0, 0, str_off, len(strings.data), 0, 0, 0, 0, 0, 0, 0)
        return bytes(buf)

    bone_names, inv_binds = _bones(check, list(bones), strings)
    sphere_rec, cone_rec = _shapes(check, list(spheres), list(cones), len(bone_names))
    corr_names = _corrective_names(check, correctives, strings)
    seen_ids, piece_recs = set(), []
    for piece in pieces:
        pcheck = _Check(f"{outfit_id}/{piece.get('id', '?')}")
        pcheck(piece.get("id") not in seen_ids, "id", "duplicate piece id")
        seen_ids.add(piece["id"])
        piece_recs.append(_piece(pcheck, piece, strings, len(bone_names), len(corr_names)))

    buf = bytearray(HEADER.size)

    def write_chunk(raw_bytes):
        if not len(raw_bytes):
            return 0
        rem = len(buf) % ALIGN
        if rem:
            buf.extend(bytes(ALIGN - rem))
        off = len(buf)
        buf.extend(raw_bytes)
        return off

    pieces_off = write_chunk(bytes(len(piece_recs) * PIECE.itemsize))
    bone_names_off = write_chunk(bone_names.tobytes())
    inv_binds_off = write_chunk(inv_binds.tobytes())
    spheres_off = write_chunk(sphere_rec.tobytes()) if len(sphere_rec) else 0
    cones_off = write_chunk(cone_rec.tobytes()) if len(cone_rec) else 0
    corr_names_off = write_chunk(corr_names.tobytes()) if len(corr_names) else 0

    heads = np.zeros(len(piece_recs), PIECE)
    for p, rec in enumerate(piece_recs):
        h = rec["head"]
        h["rest_off"] = write_chunk(rec["rest"].tobytes())
        h["inv_area_off"] = write_chunk(rec["inv_area"].tobytes())
        h["faces_off"] = write_chunk(rec["faces"].tobytes())
        h["edges_off"] = write_chunk(rec["edges"].tobytes())
        h["hinges_off"] = write_chunk(rec["hinges"].tobytes()) if len(rec["hinges"]) else 0
        h["tethers_off"] = write_chunk(rec["tethers"].tobytes()) if "tethers" in rec else 0
        h["max_distance_off"] = write_chunk(rec["max_distance"].tobytes())
        h["backstop_off"] = write_chunk(rec["backstop"].tobytes())
        h["basis_off"] = write_chunk(rec["basis"].tobytes())
        h["skin_off"] = write_chunk(rec["skin"].tobytes())
        h["direction_off"] = write_chunk(rec["direction"].tobytes())
        h["corrective_off"] = write_chunk(rec["correctives"].tobytes()) if "correctives" in rec else 0
        heads[p] = h

    strings_off = write_chunk(bytes(strings.data))
    rem = len(buf) % ALIGN
    if rem:
        buf.extend(bytes(ALIGN - rem))
    buf[pieces_off:pieces_off + len(piece_recs) * PIECE.itemsize] = heads.tobytes()
    HEADER.pack_into(buf, 0, MAGIC, VERSION, HEADER.size, len(buf), outfit_offset,
                     len(piece_recs), len(bone_names), len(sphere_rec), len(cone_rec), len(corr_names), 0,
                     strings_off, len(strings.data), bone_names_off, inv_binds_off, spheres_off, cones_off,
                     corr_names_off, pieces_off, 0)
    return bytes(buf)


def decode(data):
    """Read a version-6 garment blob back to Python/NumPy values, checking structural bounds."""
    def need(ok, message):
        if not ok:
            raise ValueError(message)

    need(len(data) >= HEADER.size, "blob shorter than header")
    (magic, version, header_size, size, id_off, piece_count, bone_count, sphere_count, cone_count,
     corrective_count, _, strings_off, strings_size, bone_names_off, inv_binds_off, spheres_off,
     cones_off, corr_names_off, pieces_off, _) = HEADER.unpack_from(data, 0)
    need(magic == MAGIC and version == VERSION and header_size == HEADER.size and size == len(data),
         f"bad garment blob header (version {version}, size {size})")
    need(piece_count <= PIECES_MAX and bone_count <= BONES_MAX and sphere_count <= SHAPES_MAX and
         cone_count <= SHAPES_MAX and corrective_count <= CORRECTIVES_MAX, "counts out of bounds")
    need(strings_off >= HEADER.size and strings_size > 0 and strings_off + strings_size <= size, "bad string table")
    strings = data[strings_off:strings_off + strings_size]
    need(strings[-1] == 0, "unterminated string table")

    def string(offset):
        need(offset < len(strings), "string offset out of range")
        return strings[offset:strings.index(0, offset)].decode("utf-8")

    def view(off, count, dtype, align=4):
        need(off >= HEADER.size and off % align == 0 and off + count * dtype.itemsize <= size, "array out of bounds")
        return np.frombuffer(data, dtype=dtype, count=count, offset=off).copy()

    outfit_id = string(id_off)
    if piece_count == 0:
        return dict(outfit_id=outfit_id, bones=[], spheres=[], cones=[], correctives=[], pieces=[])

    need(bone_count > 0, "clothed outfit needs bones")
    bname_offs = view(bone_names_off, bone_count, np.dtype("<u4"))
    inv_binds = view(inv_binds_off, bone_count, INVERSE_BIND)
    bones = [(string(int(o)), inv_binds[i]) for i, o in enumerate(bname_offs)]
    sp = view(spheres_off, sphere_count, SPHERE) if sphere_count else np.zeros(0, SPHERE)
    cn = view(cones_off, cone_count, CONE, align=1) if cone_count else np.zeros(0, CONE)
    cnames = ([string(int(o)) for o in view(corr_names_off, corrective_count, np.dtype("<u4"))]
              if corrective_count else [])
    heads = view(pieces_off, piece_count, PIECE)
    pieces = []
    for p in range(piece_count):
        h = heads[p]
        nv, nf, ne, nh = int(h["vertices"]), int(h["faces"]), int(h["edges"]), int(h["hinges"])
        kin = int(h["kinematic_count"])
        need(3 <= nv <= VERTICES_MAX and kin <= nv and nf >= 1 and 3 <= ne <= EDGES_MAX and nh <= ne and
             int(h["warp_edges"]) + int(h["weft_edges"]) <= ne and int(h["warp_hinges"]) <= nh and
             (int(h["corrective_off"]) == 0 or corrective_count > 0), "bad piece counts")
        bs = view(int(h["backstop_off"]), nv, BACKSTOP)
        corr = (view(int(h["corrective_off"]), corrective_count * nv, CORRECTIVE).reshape(corrective_count, nv)
                if int(h["corrective_off"]) else None)
        corr_arr = None
        if corr is not None:
            corr_arr = np.concatenate(
                [corr["delta"], corr["direction"], corr["backstop"]["d"][:, :, None], corr["backstop"]["k"][:, :, None]],
                axis=2)
        pieces.append(dict(
            id=string(int(h["id_off"])),
            mesh=dict(
                rest=view(int(h["rest_off"]), nv, REST),
                inv_area=view(int(h["inv_area_off"]), nv, np.dtype("<f4")),
                faces=view(int(h["faces_off"]), nf, FACE, align=2),
                edges=view(int(h["edges_off"]), ne, STRETCH_EDGE),
                hinges=view(int(h["hinges_off"]), nh, BEND_HINGE) if nh else np.zeros(0, BEND_HINGE),
                warp_edges=int(h["warp_edges"]),
                weft_edges=int(h["weft_edges"]),
                warp_hinges=int(h["warp_hinges"]),
                kinematic_count=kin,
                tethers=view(int(h["tethers_off"]), nv, TETHER) if int(h["tethers_off"]) else None,
                max_distance=view(int(h["max_distance_off"]), nv, np.dtype("<f4")),
                backstop=np.stack([bs["d"], bs["k"]], axis=1),
                basis=view(int(h["basis_off"]), nv, REST_BASIS),
            ),
            skin=view(int(h["skin_off"]), nv, SKIN),
            direction=view(int(h["direction_off"]), nv, REST),
            correctives=corr_arr,
            material={k: h["material"][k].item() for k in MATERIAL_FIELDS},
            linear_inertia=h["linear_inertia"].item(),
            angular_inertia=h["angular_inertia"].item(),
        ))
    return dict(
        outfit_id=outfit_id,
        bones=bones,
        spheres=[dict(bone=int(s["bone"]), center=s["center"], radius=s["radius"].item()) for s in sp],
        cones=[dict(a=int(c["a"]), b=int(c["b"])) for c in cn],
        correctives=cnames,
        pieces=pieces,
    )
