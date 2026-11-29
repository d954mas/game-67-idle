"""Minimal sidecar I/O, mesh cooking, blob encoding, and render binding validation.

Sidecars (`content/garments/<name>.cloth.glb`) store only the authored sim meshes, maps, layer pairs, and baked
correctives — zero build receipts, AST hashes, or provenance metadata. Structural invariants (G1 pins/maps, G2 seams,
G3 tear bounds, bind distance, and G9 look parity) run directly here during cook/bind.
"""
from dataclasses import dataclass, field
import heapq
import json
import math
from numbers import Integral
from pathlib import Path
import struct

import numpy as np

from garment_blob import MATERIAL_FIELDS, MAX_DISTANCE_MAX, encode

from . import body as B
from . import mesh as M

GLTF, JSON_CHUNK, BIN_CHUNK = 0x46546C67, 0x4E4F534A, 0x004E4942
FLOAT, U16, U32 = 5126, 5123, 5125
MAPS = (("r", "_MAX_DISTANCE"), ("d", "_BACKSTOP_DISTANCE"), ("R", "_BACKSTOP_RADIUS"))
PALETTE_MAX = 2047  # 11-bit sim vertex ids of the render binding
LOOK_WEIGHT = 0.002


# ---------------------------------------------------------------------------
# Minimal sidecar (.cloth.glb) I/O
# ---------------------------------------------------------------------------

@dataclass
class Piece:
    """One sim mesh as stored: float32 points (V, 3), faces (F, 3), 4 skin lanes, maps r/d/R/b, and correctives."""
    id: str
    label: int
    fabric: str
    points: np.ndarray
    faces: np.ndarray
    joints: np.ndarray
    weights: np.ndarray
    r: np.ndarray
    d: np.ndarray
    R: np.ndarray
    b: np.ndarray
    correctives: dict = field(default_factory=dict)


@dataclass
class Sidecar:
    """Minimal authored sidecar: skeleton nodes, skin joints, inverse binds, pieces, layer pairs, and correctives."""
    nodes: list
    joints: list
    inverse_binds: np.ndarray
    pieces: list
    layers: list = field(default_factory=list)
    correctives: list = field(default_factory=list)

    @property
    def corrective_names(self):
        return [c["name"] for c in self.correctives]

    @property
    def joint_names(self):
        return [self.nodes[j]["name"] for j in self.joints]

    def inverse_bind_matrices(self):
        return self.inverse_binds.astype(float).reshape(-1, 4, 4).transpose(0, 2, 1)

    def piece(self, piece_id):
        for p in self.pieces:
            if p.id == piece_id:
                return p
        raise KeyError(piece_id)


def skeleton(glb):
    """(nodes, joints, inverse_binds) of a model's skin for a Sidecar."""
    skin = glb.json["skins"][0]
    keep = set()
    for j in skin["joints"]:
        while j is not None and j not in keep:
            keep.add(j)
            j = glb.parent.get(j)
    order = sorted(keep)
    index = {n: i for i, n in enumerate(order)}
    nodes = []
    for n in order:
        source = glb.nodes[n]
        node = {"name": source.get("name", f"node{n}")}
        for key in ("matrix", "translation", "rotation", "scale"):
            if key in source:
                node[key] = source[key]
        children = [index[c] for c in source.get("children", []) if c in index]
        if children:
            node["children"] = children
        nodes.append(node)
    acc = glb.json["accessors"][skin["inverseBindMatrices"]]
    view = glb.json["bufferViews"][acc["bufferView"]]
    start = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    ibm = np.frombuffer(glb.bin, "<f4", 16 * len(skin["joints"]), start).reshape(-1, 16).copy()
    return nodes, [index[j] for j in skin["joints"]], ibm


class _Buffer:
    def __init__(self):
        self.data, self.views, self.accessors = bytearray(), [], []

    def add(self, array, component, kind, bounds=False):
        dtype = {FLOAT: "<f4", U16: "<u2", U32: "<u4"}[component]
        array = np.ascontiguousarray(array, dtype)
        self.data.extend(b"\0" * (-len(self.data) % 4))
        self.views.append({"buffer": 0, "byteOffset": len(self.data), "byteLength": array.nbytes})
        self.data.extend(array.tobytes())
        accessor = {"bufferView": len(self.views) - 1, "componentType": component, "count": array.shape[0], "type": kind}
        if bounds:
            accessor["min"] = [float(v) for v in array.min(0)]
            accessor["max"] = [float(v) for v in array.max(0)]
        self.accessors.append(accessor)
        return len(self.accessors) - 1


def _check_piece(p):
    n = len(p.points)
    shapes = dict(points=(n, 3), joints=(n, 4), weights=(n, 4), r=(n,), d=(n,), R=(n,), b=(n, 3))
    for name, shape in shapes.items():
        if np.shape(getattr(p, name)) != shape:
            raise ValueError(f"piece {p.id}: {name} has shape {np.shape(getattr(p, name))}, expected {shape}")
    if p.faces.ndim != 2 or p.faces.shape[1] != 3 or p.faces.min() < 0 or p.faces.max() >= n:
        raise ValueError(f"piece {p.id}: triangles must index its {n} points")
    for name, shape in p.correctives.items():
        if len(shape) != 3 or np.shape(shape[0]) != (n, 3) or np.shape(shape[1]) != (n, 3) or np.shape(shape[2]) != (n, 2):
            raise ValueError(f"piece {p.id}: corrective {name} needs (V, 3) deltas and the (V, 2) key backstop")


def write_sidecar(sidecar):
    """Serialize a Sidecar into minimal binary glTF 2 bytes."""
    buf = _Buffer()
    nodes = [dict(n) for n in sidecar.nodes]
    roots = [i for i in range(len(nodes)) if not any(i in n.get("children", []) for n in nodes)]
    meshes = []
    names = sidecar.corrective_names
    for p in sidecar.pieces:
        n = len(p.points)
        _check_piece(p)
        if list(p.correctives) != names:
            raise ValueError(f"piece {p.id}: correctives {list(p.correctives)} differ from the outfit's {names}")
        attributes = {"POSITION": buf.add(p.points, FLOAT, "VEC3", bounds=True),
                      "JOINTS_0": buf.add(p.joints, U16, "VEC4"), "WEIGHTS_0": buf.add(p.weights, FLOAT, "VEC4")}
        for name, semantic in MAPS:
            attributes[semantic] = buf.add(getattr(p, name).reshape(n, 1), FLOAT, "SCALAR")
        attributes["_BODY_DIRECTION"] = buf.add(p.b, FLOAT, "VEC3")
        primitive = {"attributes": attributes,
                     "indices": buf.add(p.faces.reshape(-1, 1), U16 if n <= 0xFFFF else U32, "SCALAR"), "mode": 4}
        mesh = {"name": f"piece:{p.id}", "primitives": [primitive], "extras": {"label": int(p.label), "fabric": p.fabric}}
        if p.correctives:
            primitive["targets"] = [{"POSITION": buf.add(dx, FLOAT, "VEC3", bounds=True),
                                     "_BODY_DIRECTION": buf.add(db, FLOAT, "VEC3"),
                                     "_BACKSTOP_DISTANCE": buf.add(np.reshape(bs, (n, 2))[:, :1], FLOAT, "SCALAR"),
                                     "_BACKSTOP_RADIUS": buf.add(np.reshape(bs, (n, 2))[:, 1:], FLOAT, "SCALAR")}
                                    for dx, db, bs in p.correctives.values()]
            mesh["weights"] = [0.0] * len(p.correctives)
            mesh["extras"]["targetNames"] = list(p.correctives)
        meshes.append(mesh)
        nodes.append({"name": f"piece:{p.id}", "mesh": len(meshes) - 1, "skin": 0})
    skin = {"joints": list(sidecar.joints), "inverseBindMatrices": buf.add(sidecar.inverse_binds, FLOAT, "MAT4")}
    extras = {}
    if sidecar.layers:
        extras["layers"] = [list(pair) for pair in sidecar.layers]
    if sidecar.correctives:
        extras["correctives"] = list(sidecar.correctives)
    doc = {"asset": {"version": "2.0", "generator": "garment-cloth sidecar"},
           **({"extras": extras} if extras else {}),
           "scene": 0, "scenes": [{"nodes": roots + list(range(len(sidecar.nodes), len(nodes)))}],
           "nodes": nodes, "meshes": meshes, "skins": [skin],
           "accessors": buf.accessors, "bufferViews": buf.views, "buffers": [{"byteLength": len(buf.data)}]}
    text = json.dumps(doc, separators=(",", ":"), ensure_ascii=False, allow_nan=False).encode("utf-8")
    text += b" " * (-len(text) % 4)
    data = bytes(buf.data) + b"\0" * (-len(buf.data) % 4)
    body = struct.pack("<II", len(text), JSON_CHUNK) + text + struct.pack("<II", len(data), BIN_CHUNK) + data
    return struct.pack("<III", GLTF, 2, 12 + len(body)) + body


def read_sidecar(data):
    """Deserialize binary glTF 2 sidecar bytes into a Sidecar."""
    data = bytes(data)
    magic, version, total = struct.unpack_from("<III", data)
    size, kind = struct.unpack_from("<II", data, 12)
    if magic != GLTF or version != 2 or total != len(data) or kind != JSON_CHUNK:
        raise ValueError("not a binary glTF 2 sidecar")
    doc = json.loads(data[20:20 + size])
    bsize, bkind = struct.unpack_from("<II", data, 20 + size)
    if bkind != BIN_CHUNK:
        raise ValueError("the sidecar has no binary chunk")
    binary = data[28 + size:28 + size + bsize]
    dtypes = {FLOAT: "<f4", U16: "<u2", U32: "<u4"}
    width = {"SCALAR": 1, "VEC3": 3, "VEC4": 4, "MAT4": 16}

    def accessor(i):
        a = doc["accessors"][i]
        view = doc["bufferViews"][a["bufferView"]]
        return np.frombuffer(binary, dtypes[a["componentType"]], a["count"] * width[a["type"]],
                             view["byteOffset"]).reshape(a["count"], width[a["type"]]).copy()

    skins = doc.get("skins", [])
    if len(skins) != 1:
        raise ValueError("a sidecar has one skin")
    mesh_nodes = [i for i, n in enumerate(doc["nodes"]) if "mesh" in n]
    first = min(mesh_nodes, default=len(doc["nodes"]))
    if mesh_nodes != list(range(first, len(doc["nodes"]))):
        raise ValueError("the sidecar's piece nodes must follow its skeleton nodes")
    pieces = []
    for mesh in doc["meshes"]:
        if not mesh["name"].startswith("piece:") or len(mesh["primitives"]) != 1:
            raise ValueError(f"sidecar mesh {mesh['name']!r} is not one piece primitive")
        prim = mesh["primitives"][0]
        a = prim["attributes"]
        maps = {name: accessor(a[semantic]).ravel() for name, semantic in MAPS}
        names = mesh.get("extras", {}).get("targetNames", [])
        targets = prim.get("targets", [])
        if len(names) != len(targets):
            raise ValueError(f"{mesh['name']}: every morph target needs a name")
        if any(set(t) != {"POSITION", "_BODY_DIRECTION", "_BACKSTOP_DISTANCE", "_BACKSTOP_RADIUS"} for t in targets):
            raise ValueError(f"{mesh['name']}: corrective target must hold POSITION, _BODY_DIRECTION, and key backstop")
        correctives = {name: (accessor(t["POSITION"]), accessor(t["_BODY_DIRECTION"]),
                              np.concatenate([accessor(t["_BACKSTOP_DISTANCE"]), accessor(t["_BACKSTOP_RADIUS"])], 1))
                       for name, t in zip(names, targets)}
        pieces.append(Piece(id=mesh["name"][len("piece:"):], label=int(mesh["extras"]["label"]),
                            fabric=mesh["extras"]["fabric"], points=accessor(a["POSITION"]),
                            faces=accessor(prim["indices"]).reshape(-1, 3).astype(np.int64),
                            joints=accessor(a["JOINTS_0"]), weights=accessor(a["WEIGHTS_0"]), b=accessor(a["_BODY_DIRECTION"]),
                            correctives=correctives, **maps))
    extras = doc.get("extras", {})
    return Sidecar(nodes=doc["nodes"][:first], joints=skins[0]["joints"],
                   inverse_binds=accessor(skins[0]["inverseBindMatrices"]), pieces=pieces,
                   layers=[tuple(pair) for pair in extras.get("layers", [])],
                   correctives=list(extras.get("correctives", [])))


# ---------------------------------------------------------------------------
# Mesh & blob cooking + structural validation
# ---------------------------------------------------------------------------

def _tethers(points, adjacent, pins, slack):
    graph = [[] for _ in points]
    for a, b in adjacent:
        length = np.linalg.norm(points[b] - points[a])
        graph[a].append((b, length))
        graph[b].append((a, length))
    nearest = [(float("inf"), -1)] * len(points)
    queue = []
    for pin in set(pins):
        nearest[pin] = (0, pin)
        heapq.heappush(queue, (0, pin, pin))
    while queue:
        length, pin, i = heapq.heappop(queue)
        if nearest[i] != (length, pin):
            continue
        for j, edge_length in graph[i]:
            candidate = (length + edge_length, pin)
            if candidate < nearest[j]:
                nearest[j] = candidate
                heapq.heappush(queue, (*candidate, j))
    return [(pin, length * slack if pin >= 0 else 0.0) for length, pin in nearest]


def cook_mesh(name, points, faces, pins, *, wearable=False, tether_slack=None,
              edge_kinds=None, max_distance=None, backstop=None):
    """Validate and build one ClothMesh dict for garment_blob.encode (including G1 structural checks)."""
    points = np.asarray(points, dtype=np.float64)
    if points.ndim != 2 or points.shape[1] != 3 or not np.isfinite(points).all() or not 3 <= len(points) <= 512:
        raise ValueError(f"{name}: invalid positions or vertex capacity exceeded")
    if np.any(np.abs(points) > np.finfo(np.float32).max):
        raise ValueError(f"{name}: positions exceed single-precision range")
    faces = [tuple(int(i) for i in f) for f in faces]
    pins = [int(i) for i in pins]

    def vertex_index(i):
        return isinstance(i, Integral) and not isinstance(i, bool) and 0 <= i < len(points)

    if not all(vertex_index(i) for i in pins):
        raise ValueError(f"{name}: invalid pin index")
    if tether_slack is not None and (not math.isfinite(tether_slack) or tether_slack < 1.0):
        raise ValueError(f"{name}: tether_slack must be at least 1")
    areas = np.zeros(len(points))
    adjacent = {}
    seen_faces = set()
    for face in faces:
        if len(face) != 3 or not all(vertex_index(i) for i in face):
            raise ValueError(f"{name}: invalid triangle")
        a, b, c = face
        key = tuple(sorted(face))
        area = np.linalg.norm(np.cross(points[b] - points[a], points[c] - points[a])) * 0.5
        if area < 1e-8 or key in seen_faces:
            raise ValueError(f"{name}: duplicate or degenerate triangle {face}")
        seen_faces.add(key)
        areas[[a, b, c]] += area / 3
        for i, j, k in ((a, b, c), (b, c, a), (c, a, b)):
            sides = adjacent.setdefault(tuple(sorted((i, j))), [])
            if sides and (len(sides) > 1 or sides[0][:2] != (j, i)):
                raise ValueError(f"{name}: nonmanifold edge or inconsistent winding at {i}, {j}")
            sides.append((i, j, k))
    if np.any(areas == 0) or len(adjacent) > 1536:
        raise ValueError(f"{name}: orphan vertex or edge capacity exceeded")
    if wearable:
        pin_set = set(pins)
        if len(pin_set) == len(points):
            raise ValueError(f"{name}: wearable needs a pin on each connected piece and a movable surface")
        comp = M.components(np.asarray(faces, np.int64), len(points))
        pin_mask = np.zeros(len(points), bool)
        if pins:
            pin_mask[pins] = True
        per_comp = np.bincount(comp, weights=pin_mask, minlength=int(comp.max()) + 1)
        if np.any(per_comp < 2):
            raise ValueError(f"{name}: wearable needs at least two pins on each connected piece")
    inv = 1 / areas
    if max_distance is None:
        max_distance = np.full(len(points), MAX_DISTANCE_MAX)
        max_distance[pins] = 0
    max_distance = np.asarray(max_distance, dtype=np.float64)
    if (max_distance.shape != (len(points),) or not np.isfinite(max_distance).all() or np.any(max_distance < 0) or
            np.any(max_distance > MAX_DISTANCE_MAX) or np.any(max_distance[pins] != 0)):
        raise ValueError(f"{name}: max_distance must be finite, non-negative and zero on the pins")
    backstop = np.zeros((len(points), 2)) if backstop is None else np.asarray(backstop, dtype=np.float64)
    if (backstop.shape != (len(points), 2) or not np.isfinite(backstop[:, 0]).all() or np.isnan(backstop).any() or
            np.any(backstop < 0)):
        raise ValueError(f"{name}: backstop must be (d, R) per vertex, d finite, both non-negative (R = inf is a plane)")
    edges = []
    for key, sides in adjacent.items():
        a, b, c = sides[0]
        d = sides[1][2] if len(sides) == 2 else -1
        axis = points[b] - points[a]
        length = np.linalg.norm(axis)
        angle = 0
        if d >= 0:
            n1 = np.cross(axis, points[c] - points[a])
            n2 = np.cross(points[d] - points[a], axis)
            angle = math.atan2(np.dot(axis / length, np.cross(n1, n2)), np.dot(n1, n2))
        kind = int(edge_kinds.get(key, 0)) if edge_kinds is not None else 0
        if kind not in (0, 1, 2):
            raise ValueError(f"{name}: invalid edge kind {kind} at {key}")
        edges.append((a, b, c, d, float(length), float(angle), kind))
    tethers = _tethers(points, adjacent, pins, tether_slack) if tether_slack is not None and pins else None
    return dict(rest=points, inv_area=inv, faces=[tuple(f) for f in faces], edges=edges, tethers=tethers,
                max_distance=max_distance, backstop=backstop)


def depfile_text(target, dependencies):
    """One Make depfile rule with absolute paths escaped the way Ninja reads them."""
    def escape(path):
        return Path(path).resolve().as_posix().replace("$", "$$").replace("#", "\\#").replace(" ", "\\ ")
    return escape(target) + ": " + " ".join(escape(p) for p in sorted(dependencies, key=str)) + "\n"


def shapes(colliders, joints, inverse_binds):
    """Spheres (joint index, centre in bone space, radius) and cones of a garment.colliders.v1 document."""
    spheres = []
    for s in colliders["spheres"]:
        j = joints.index(s["bone"])
        centre = inverse_binds[j][:3] @ np.append(np.asarray(s["center"], float), 1.0)
        spheres.append((j, centre, float(s["radius"])))
    return spheres, [tuple(c) for c in colliders["cones"]]


def cook(outfit_id, sidecar_data, model, fabrics, colliders, inertia, *, validate=True):
    """(blob, streams, report) of one outfit sidecar bound onto its render model."""
    sc = read_sidecar(sidecar_data)
    data, report = cook_blob(outfit_id, sc, model, fabrics, colliders, inertia)
    return data, bind_model(model, sc, validate=validate), report


def cook_blob(outfit_id, sc, model, fabrics, colliders, inertia):
    """(blob, report) of a Sidecar without render binding."""
    joints = sc.joint_names
    if joints != model.joints:
        raise ValueError(f"{outfit_id}: the sidecar's skeleton is not the model's skin")
    ibm = sc.inverse_bind_matrices()
    if not np.array_equal(ibm.astype(np.float32), np.asarray(model.glb.inverse_binds()).astype(np.float32)):
        raise ValueError(f"{outfit_id}: the sidecar's inverse binds differ from the model's")
    spheres, cones = shapes(colliders, joints, ibm) if colliders else ([], [])
    used = {s[0] for s in spheres}
    names = sc.corrective_names
    records, report = [], []
    for p in sc.pieces:
        name = f"{outfit_id}/{p.id}"
        material = {k: v for k, v in fabrics[p.fabric].items() if k in MATERIAL_FIELDS}
        points = p.points.astype(np.float64)
        r = p.r.astype(np.float64)
        if np.any(r > 1.0):
            raise ValueError(f"{name}: authored max_distance exceeds 1.0 m")
        pins = np.flatnonzero(r == 0)
        mesh = cook_mesh(name, points, p.faces, pins, wearable=True,
                         tether_slack=1 + material.get("max_edge_strain", 0.0),
                         edge_kinds=M.classify_edges(points, p.faces, pins), max_distance=r,
                         backstop=np.column_stack([p.d, p.R]).astype(np.float64))
        lanes = p.joints.astype(int)
        used |= set(np.unique(lanes[p.weights > 0]).tolist())
        render = sum(int(np.count_nonzero(label == p.label)) for label in model.labels)
        shapes_of = (np.stack([np.concatenate(p.correctives[k], axis=1) for k in names]).astype(np.float64)
                     if names else None)
        records.append(dict(id=p.id, mesh=mesh, skin=dict(bone=lanes, weight=p.weights.astype(np.float64)),
                            direction=p.b.astype(np.float64), material=material, render_vertices=render,
                            linear_inertia=inertia[0], angular_inertia=inertia[1], correctives=shapes_of))
        report.append(dict(id=p.id, sim_vertices=len(points), pins=len(pins), render_vertices=render,
                           correctives=list(p.correctives)))
    if sum(len(p.points) for p in sc.pieces) > PALETTE_MAX:
        raise ValueError(f"{outfit_id}: sim vertices exceed the {PALETTE_MAX}-entry render palette")
    bone_names = sorted(joints[j] for j in used)
    index = np.full(len(joints), -1)
    for i, n in enumerate(bone_names):
        index[joints.index(n)] = i
    for record in records:
        mapped = index[record["skin"]["bone"]]
        record["skin"]["bone"] = np.where(mapped >= 0, mapped, 0)
    bones = [(n, ibm[joints.index(n)][:3].ravel()) for n in bone_names]
    data = encode(outfit_id, records, bones=bones, spheres=[(int(index[j]), c[:3], rad) for j, c, rad in spheres],
                  cones=cones, correctives=names)
    return data, report


def bind_model(model, sc, *, validate=True):
    """Build `_GARMENT` streams per primitive in one grow() pass, validating seams (G2), cuts (G3), and bind distance."""
    offsets = np.cumsum([0] + [len(p.points) for p in sc.pieces])
    streams = [None] * len(model.primitives)
    for p, offset in zip(sc.pieces, offsets):
        kinematic = p.r == 0
        marks = model.marks(p.label) if validate else None
        for k, label in enumerate(model.labels):
            take = label == p.label
            if not take.any():
                continue
            sim_pts = p.points.astype(float)
            binding = M.grow(model.positions[k], model.faces[k], take, sim_pts, p.faces, kinematic)
            if validate:
                where = f"{p.id}/{model.materials[k]}"
                must = marks[k]["labelled"] & (marks[k]["seam"] | marks[k]["split"])
                seam, amount = M.seam_breaks(binding, must, kinematic)
                if len(seam):
                    raise ValueError(f"{where}: {len(seam)} seam render vertices bind to free cloth (max amount {amount.max():.3f})")
                edges, excess = M.torn(binding, model.positions[k], model.faces[k], take)
                if len(edges):
                    raise ValueError(f"{where}: {len(edges)} torn render edges across sim cut (worst {excess.max() * 1000:.1f} mm)")
                bound = np.flatnonzero(take & (binding.triangle >= 0))
                corners = sim_pts[p.faces[binding.triangle[bound]]]
                dist = np.linalg.norm(model.positions[k][bound] - np.einsum("nk,nkj->nj", binding.bary[bound], corners), axis=1)
                over = dist - binding.longest[binding.triangle[bound]]
                if np.any(over > B.RESOLUTION):
                    raise ValueError(f"{where}: {int(np.sum(over > B.RESOLUTION))} render vertices exceed triangle bind distance "
                                     f"(worst {over.max() * 1000:.1f} mm)")
            if streams[k] is None:
                streams[k] = np.zeros((len(label), 4), "<u2")
            amount = binding.amount(kinematic)
            for v in np.flatnonzero(take):
                corners = p.faces[binding.triangle[v]]
                streams[k][v] = M.pack(*(int(offset) + corners + 1), *binding.bary[v], amount[v])
    return streams


def validate_look(base_model, look_model, weight_tol=LOOK_WEIGHT):
    """Verify a look model's cloth region matches its base outfit model (positions, labels, skin weights)."""
    def signature(m):
        rows = {}
        for k, (x, label) in enumerate(zip(m.positions, m.labels)):
            if not np.any(label > 0):
                continue
            w = m.weights(k)
            for i in np.flatnonzero(label > 0):
                rows[(m.materials[k], tuple(np.round(x[i], 6)))] = (int(label[i]), w[i])
        return rows, m.joints

    base, joints = signature(base_model)
    look, look_joints = signature(look_model)
    if look_joints != joints:
        raise ValueError(f"{look_model.path}: skeleton joints differ from base outfit {base_model.path}")
    differ = sorted(base.keys() ^ look.keys())
    differ += [k for k in base.keys() & look.keys()
               if base[k][0] != look[k][0] or np.abs(base[k][1] - look[k][1]).max() > weight_tol]
    if differ:
        raise ValueError(f"{look_model.path}: cloth region differs from {base_model.path} at {len(differ)} positions "
                         f"(first: {differ[0]})")


def stage_model(path, streams):
    """Return GLB bytes of the model with `_GARMENT` added to every bound primitive."""
    document, binary = M.G.parse_glb(Path(path).read_bytes(), str(path))
    binary = bytearray(binary)
    for primitive, stream in zip(document["meshes"][0]["primitives"], streams):
        if stream is None or not stream.any():
            continue
        if "_GARMENT" in primitive["attributes"]:
            raise ValueError(f"{path}: the model already carries a cooked _GARMENT attribute")
        data = np.ascontiguousarray(stream, "<u2").tobytes()
        binary.extend(b"\0" * (-len(binary) % 4))
        document["bufferViews"].append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data), "target": 34962})
        primitive["attributes"]["_GARMENT"] = len(document["accessors"])
        document["accessors"].append({"bufferView": len(document["bufferViews"]) - 1, "componentType": 5123,
                                      "count": len(stream), "type": "VEC4"})
        binary.extend(data)
    return M.G.encode_glb(document, bytes(binary))
