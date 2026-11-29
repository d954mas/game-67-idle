"""The render model an outfit is authored on, read through the shared GLB library: its skin, its labelled cloth
regions and the poses of its skeleton.

`_CLOTH_PIECE` (float, integer values) labels the render vertices that follow a piece's sim mesh; 0 is not cloth.
Weights are dense (vertices, skin joints) in the order of the model's skin."""
import importlib.util
from pathlib import Path

import numpy as np

from .sheet import outer_faces, sewn_sheet

STUDIO = Path(__file__).resolve().parents[4]
LABEL = "_CLOTH_PIECE"
# Two render vertices closer than this are one position: the outfit generators split skin and cloth at a seam
# without moving either side.
COINCIDENT_M = 1e-6


SHARED_GLB = STUDIO / "ai_studio/assets/tools/blender/lib/glb.py"


def _shared_glb():
    # Loaded under its own name: game tools put another module called `glb` on the path.
    spec = importlib.util.spec_from_file_location("garment_shared_glb", SHARED_GLB)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


G = _shared_glb()


def load(path):
    """A glTF file through the shared GLB library."""
    return G.Glb.load(path)


class RenderModel:
    """A skinned render model: primitives by material name, labels, rest positions and dense weights."""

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
        """Dense (vertices, joints) skin weights of primitive k."""
        ids, w = self.glb.skin_streams(self.primitives[k])
        out = np.zeros((len(self.positions[k]), len(self.joints)))
        if ids is not None:
            np.add.at(out, (np.arange(len(out))[:, None], ids), w)
        return out

    def unlabelled_points(self):
        return np.concatenate([x[label == 0] for x, label in zip(self.positions, self.labels)])

    def marks(self, label):
        """Per primitive (None where the label is absent), over its render vertices:
        - labelled: the vertex carries the label;
        - height: 0 at the top of the piece's region and 1 at its bottom (NaN off the region), over every corner of
          the region in every primitive with the label, the unlabelled row it is sewn to included;
        - split: a labelled vertex at the position of an unlabelled one, which must stay with it or the seam cracks;
        - seam: a labelled vertex of a triangle with an unlabelled corner, sewn to skinned render geometry."""
        from scipy.spatial import cKDTree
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

    def surface(self, materials):
        """(points, faces, weights) of the named primitives as one surface: the fallback body of B.3."""
        points, faces, weights, offset = [], [], [], 0
        for k, m in enumerate(self.materials):
            if m in materials:
                points.append(self.positions[k])
                faces.append(self.faces[k] + offset)
                weights.append(self.weights(k))
                offset += len(self.positions[k])
        if not points:
            raise ValueError(f"{self.path}: none of the body primitives {sorted(materials)}")
        return Surface(np.concatenate(points), np.concatenate(faces), np.concatenate(weights), self.joints)

    def normals(self, materials):
        out = []
        for k, m in enumerate(self.materials):
            if m in materials:
                a = self.primitives[k]["attributes"]
                if "NORMAL" in a:
                    n = self.glb.accessor(a["NORMAL"])
                else:
                    x, f = self.positions[k], self.faces[k]
                    n = np.zeros_like(x)
                    for col in f.T:
                        np.add.at(n, col, np.cross(x[f[:, 1]] - x[f[:, 0]], x[f[:, 2]] - x[f[:, 0]]))
                out.append(n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12))
        return np.concatenate(out)


class Surface:
    """A triangle surface with skin weights on joints, the source of a weights transfer."""

    def __init__(self, points, faces, weights, joints):
        self.points, self.faces = np.asarray(points, float), np.asarray(faces, np.int64)
        self.weights, self.joints = np.asarray(weights, float), list(joints)


class RenderPiece:
    """The render region one piece moves: the triangles of its source primitive with a labelled corner.

    Per render vertex of the primitive:
    - labelled: the vertex carries this piece's label;
    - height: 0 at the top of the piece's region and 1 at its bottom (NaN off the region in this primitive), over
      every corner of the region in every primitive with the label, the unlabelled row it is sewn to included;
    - split: a labelled vertex at the position of an unlabelled one, which must stay with it or the seam cracks;
    - seam: a labelled vertex of a triangle with an unlabelled corner (see RenderModel.marks).
    sheet: the outer sewn sheet of the region (its points, triangles and the render vertex of each sheet vertex),
    which `Piece.create` turns into the sim mesh."""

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
        # The sheet is the largest sewn component; the rest (piping, an overlaid detail) still binds to the sim mesh,
        # so the build reports it and the bind gate measures how far it lies from what carries it.
        self.sheet_dropped = int(len(outer_region) - len(kept))
        self.weights = model.weights(k)

    @property
    def sewn(self):
        """The render vertices that must move with skinning: the unlabelled ones the piece is sewn to and the labelled
        copies of them (split)."""
        return ~self.labelled | self.split

    def surface(self):
        """The sheet with the render weights of its vertices: today's weights source."""
        return Surface(self.sheet_points, self.sheet_faces, self.weights[self.sheet_render], self.model.joints)


def skin_matrices(glb, joints, inverse_binds, worlds):
    """(frames, joints, 4, 4) joint world x inverse bind, from posed_worlds' {node: (frames, 4, 4)}."""
    nodes = [glb.node_index(name) for name in joints]
    return np.stack([worlds[n] for n in nodes], axis=1) @ np.asarray(inverse_binds, float)[None]


def clip_worlds(glb, clip, times):
    """{node: (frames, 4, 4)} of the model posed by a clip file's channels (matched by node name)."""
    return glb.posed_worlds(clip.channels(0), times)


def rest_worlds(glb):
    rest = glb.world_rest()
    return {i: m[None] for i, m in rest.items()}


def clips(manifest):
    """[(name, path)] of the clips an animation manifest lists; its resource paths are relative to the game root,
    the nearest folder above the manifest that holds them."""
    import json
    manifest = Path(manifest).resolve()
    doc = json.loads(manifest.read_text(encoding="utf-8"))
    first = doc["animations"][0]["resource"]
    root = next(a for a in manifest.parents if (a / first).is_file())
    return [(a["name"], root / a["resource"]) for a in doc["animations"]]


def seated(manifest):
    """Names of the seated clips of an animation manifest (`game.state` "seated"). An outfit is shown seated only in
    those its declaration clears (`seated`), so they are the only seated clips its build and gates read (`gated`)."""
    import json
    doc = json.loads(Path(manifest).read_text(encoding="utf-8"))
    return {a["name"] for a in doc["animations"] if a.get("game", {}).get("state") == "seated"}


def gameplay(manifest):
    """Names of the clips a game may show on any outfit (`game.gameplay` true in the manifest): the one source both the
    game's code and an outfit's gates read."""
    import json
    doc = json.loads(Path(manifest).read_text(encoding="utf-8"))
    return {a["name"] for a in doc["animations"] if a.get("game", {}).get("gameplay")}


def gated(manifest, cleared, places=()):
    """Names of the clips an outfit is gated on, in manifest order: the gameplay clips and the clips the game's places
    show it in (`places`), and the seated clips its declaration clears; a seated clip it is not cleared for is none of
    them, wherever a place plays it (the cook reports that place). A name the manifest lacks is refused."""
    names = [name for name, _ in clips(manifest)]
    unknown = sorted((set(places) | set(cleared)) - set(names))
    if unknown:
        raise ValueError(f"clips {unknown} are not in {manifest}")
    seats = seated(manifest)
    wanted = (gameplay(manifest) | set(places)) - seats | set(cleared)
    return [name for name in names if name in wanted]


def shown(manifest, names):
    """[(name, path)] of the named clips of a manifest, in its order: the clips an outfit is gated on (`gated`, as its
    sidecar records them)."""
    names = set(names)
    return [(name, path) for name, path in clips(manifest) if name in names]


def skin_points(points, weights, matrices):
    """Linear blend skinning of rest points (V, 3) with dense weights (V, J) by matrices (frames, J, 4, 4):
    (frames, V, 3)."""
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
    """Unit directions skinned by each vertex's blended rotation, (frames, V, 3)."""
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
