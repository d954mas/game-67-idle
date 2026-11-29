"""Corrective shape baking: settle cloth in a key pose via garment_host and iterate to a fixed point.

The cache key stored on each corrective record inside `.cloth.glb` hashes only the actual bake inputs: piece geometry
and maps, colliders file, key/played clips, and the request (including seat planes) — never Python AST or runtime hashes.
"""
import hashlib
import json
from pathlib import Path

import numpy as np

from garment_blob import decode
from . import body as B
from . import cook as CK
from . import host as H
from . import mesh as M

MAX_PASSES = 64
FLOOR = np.array([[0.0, 1.0, 0.0, 0.0]])
DRIFT_PERCENTILE = 99


def best_pass(scores):
    return min(range(len(scores)), key=lambda k: (scores[k], k))


def body_rule(decoded, body, thicknesses):
    pins = [np.asarray(p["mesh"]["max_distance"]) == 0 for p in decoded["pieces"]]
    faces = [np.asarray(p["mesh"]["faces"], int) for p in decoded["pieces"]]

    def maps(piece, points):
        b, d, R, _ = B.backstop(points, faces[piece], pins[piece], body, thicknesses[piece])
        return b, d, R
    return maps


def state_digest(pieces):
    """Hash of everything a bake reads from the sidecar pieces except their correctives."""
    h = hashlib.sha256()
    for p in pieces:
        h.update(p.id.encode())
        h.update(p.fabric.encode())
        for array in (p.points, p.faces, p.joints, p.weights, p.r, p.d, p.R, p.b):
            h.update(np.ascontiguousarray(array).tobytes())
    return h.hexdigest()


def _file_sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def posed_body(body, glb, joints, worlds):
    matrices = M.skin_matrices(glb, joints, glb.inverse_binds(), worlds)
    points = M.skin_points(body.points, body.weights, matrices)[0]
    normals = M.skin_directions(body.normals, body.weights, matrices)[0]
    return B.Body(points, body.faces, normals, body.weights, body.joints)


def drift(host, decoded):
    out = []
    for p, piece in enumerate(decoded["pieces"]):
        free = np.asarray(piece["mesh"]["max_distance"]) > 0
        x, (ref, _) = host.positions(p), host.reference(p)
        gap = np.linalg.norm(x - ref, axis=1)[free]
        out.append(float(np.percentile(gap, DRIFT_PERCENTILE)) if len(gap) else 0.0)
    return out


class LayerRoom:
    """Keep layered pieces separated by inner max distance + combined thickness across key and played clips."""

    MARGIN = B.RESOLUTION
    PASSES = 8

    def __init__(self, sc, pairs, body, thicknesses, frames):
        index = {p.id: k for k, p in enumerate(sc.pieces)}
        self.frames = frames
        self.dense = []
        for p in sc.pieces:
            w = np.zeros((len(p.points), len(sc.joint_names)))
            np.add.at(w, (np.arange(len(w))[:, None], p.joints.astype(int)), p.weights.astype(float))
            self.dense.append(w)
        self.pieces = sc.pieces
        self.pairs = []
        for outer, inner in pairs:
            o, i = sc.piece(outer), sc.piece(inner)
            t_hit, face, bary = B.layer_hits(o, i, body.points, body.faces)
            all_hit = np.flatnonzero(np.isfinite(t_hit))
            corners = i.faces[face[all_hit]]
            b = bary[all_hit]
            r_in = np.einsum("nk,nk->n", b, i.r.astype(float)[corners])
            keep = (o.r[all_hit] > 0) | (r_in > 0)
            hit = all_hit[keep]
            corners, b, r_in = corners[keep], b[keep], r_in[keep]
            room = r_in + thicknesses[index[outer]] + thicknesses[index[inner]]
            self.pairs.append(dict(name=f"{outer}>{inner}", outer=index[outer], inner=index[inner], hit=hit,
                                   outer_free=o.r[hit] > 0, inner_free=i.r[corners] > 0,
                                   corners=corners, bary=b, room=room))

    def _configuration(self, k, shape):
        p = self.pieces[k]
        return p.points.astype(float) + shape[0], p.b.astype(float) + shape[1]

    def gaps(self, shapes, pair):
        hit, o, i = pair["hit"], pair["outer"], pair["inner"]
        points_o, b_o = self._configuration(o, shapes[o])
        points_i, _ = self._configuration(i, shapes[i])
        outer = M.skin_points(points_o[hit], self.dense[o][hit], self.frames)
        toward = M.skin_directions(b_o[hit], self.dense[o][hit], self.frames)
        posed = M.skin_points(points_i, self.dense[i], self.frames)
        inner = np.einsum("nk,fnkj->fnj", pair["bary"], posed[:, pair["corners"]])
        return np.einsum("fnj,fnj->fn", inner - outer, toward).min(0), toward[0]

    def separate(self, drape, shapes):
        moved = [np.array(x, float) for x in drape]
        short = False
        for pair in self.pairs:
            g, toward = self.gaps(shapes, pair)
            lack = pair["room"] + self.MARGIN - g
            thin = lack > 0
            if not thin.any():
                continue
            free_outer = thin & pair["outer_free"]
            if free_outer.any():
                short = True
                moved[pair["outer"]][pair["hit"][free_outer]] -= (lack[free_outer] + self.MARGIN)[:, None] * toward[free_outer]
            pinned_outer = thin & ~pair["outer_free"]
            if pinned_outer.any():
                best_mag, best_vec = {}, {}
                for row in np.flatnonzero(pinned_outer):
                    free_mask = pair["inner_free"][row]
                    b = pair["bary"][row]
                    denom = float(np.sum(b[free_mask] ** 2))
                    if denom <= 1e-12:
                        continue
                    scale = (float(lack[row]) + self.MARGIN) / denom
                    d_in = toward[row]
                    for k in range(3):
                        if not free_mask[k] or b[k] <= 0.0:
                            continue
                        c = int(pair["corners"][row, k])
                        mag = scale * float(b[k])
                        if mag > best_mag.get(c, 0.0):
                            best_mag[c] = mag
                            best_vec[c] = mag * d_in
                if best_vec:
                    short = True
                    inner_pts = moved[pair["inner"]]
                    for c, vec in best_vec.items():
                        inner_pts[c] += vec
        return moved if short else None

    def distances(self, shapes, moved):
        out = [tuple(np.array(a, float) for a in s) for s in shapes]
        record = {}
        for pair in self.pairs:
            g, _ = self.gaps(shapes, pair)
            key = out[pair["outer"]][2]
            free_o = pair["outer_free"]
            key[pair["hit"][free_o], 0] = np.maximum(g[free_o] - pair["room"][free_o] - self.MARGIN, 0.0)
            shift = moved[pair["outer"]][pair["hit"]]
            inner_shift = moved[pair["inner"]]
            record[pair["name"]] = dict(moved=int(np.sum(shift > 0) + np.sum(inner_shift > 0)),
                                        moved_mm=round(float(max(shift.max(initial=0), inner_shift.max(initial=0))) * 1000, 2),
                                        short=int(np.sum(g < pair["room"])), vertices=int(len(pair["hit"])))
        return out, record


def clear_body(drape, decoded, body, thicknesses, scale=1.0):
    """Project free backstop-bearing vertices closer than scale * thickness to the posed body outward."""
    if body is None:
        return drape
    out = []
    for x, piece, t in zip(drape, decoded["pieces"], thicknesses):
        pts = np.array(x, float)
        mesh = piece["mesh"]
        active = (np.asarray(mesh["max_distance"]) > 0) & (np.asarray(mesh["backstop"])[:, 1] >= 0)
        if active.any():
            q = pts[active]
            _, _, distance, closest, normal = body.closest(q)
            inside = H.inside_closed(q, body.points, body.faces)
            sd = np.where(inside, -distance, distance)
            target = scale * t
            deep = sd < target
            if deep.any():
                idx = np.flatnonzero(active)[deep]
                pts[idx] = closest[deep] + (target + B.RESOLUTION) * normal[deep]
        out.append(pts)
    return out


def drape_shapes(decoded, key, skeleton, drape, maps, layers=None, body=None, thicknesses=None, clear_scale=1.0):
    drape = [np.asarray(x, float) for x in drape]
    if body is not None and thicknesses is not None:
        drape = clear_body(drape, decoded, body, thicknesses, scale=clear_scale)
    moved = [np.zeros(len(x)) for x in drape]
    for k in range(LayerRoom.PASSES + 1):
        measured = [maps(p, x) for p, x in enumerate(drape)]
        turned = H.deltas(decoded, key, skeleton, drape, [b for b, _, _ in measured])
        shapes = [(delta, turn, np.column_stack([d, R])) for (delta, turn), (_, d, R) in zip(turned, measured)]
        if layers is None:
            return shapes, {}
        again = layers.separate(drape, shapes) if k < LayerRoom.PASSES else None
        if again is None:
            break
        for p, (a, b) in enumerate(zip(drape, again)):
            moved[p] += np.linalg.norm(b - a, axis=1)
        drape = again
    return layers.distances(shapes, moved)


def bake(blob, index, skeleton, rest, key, convexes, body, thicknesses, max_passes=MAX_PASSES, hold_s=2.5,
         procedure=None, floor=FLOOR, library=None, layers=None, posed=None):
    """Iteratively drape and re-center corrective `index` until p99 drift over a 2.5 s hold is within fabric thickness."""
    procedure = {**dict(settle_in_s=0.5, ramp_s=1.0, rise_s=0.5, settle_s=2.0, hz=H.POSE_HZ), **(procedure or {})}
    decoded = decode(blob)
    rising = [np.asarray(c, float).reshape(-1, 4) for c in convexes]
    fixed = [np.asarray(floor, float).reshape(-1, 4)]
    weights = np.zeros(len(decoded["correctives"]))
    weights[index] = 1.0
    thickness = np.asarray(thicknesses, float)
    maps = body if callable(body) else body_rule(decoded, body, thickness)
    clear = posed if callable(body) else body

    passes = []
    with H.Host(blob, skeleton, library) as host:
        drape = H.bake(host, rest, key, rising=rising, fixed=fixed, thickness=float(thickness.max()),
                       settle_in_s=procedure["settle_in_s"], ramp_s=procedure["ramp_s"], rise_s=procedure["rise_s"],
                       settle_s=procedure["settle_s"], hz=procedure["hz"])
        shapes, layer_record = drape_shapes(decoded, key, skeleton, drape, maps, layers, body=clear,
                                            thicknesses=thickness)
        kept, scores = [], []
        prev_diff = None
        vstep = [np.ones((n, 1)) for n in host.vertices]
        for _ in range(max_passes):
            for p, shape in enumerate(shapes):
                host.set_corrective(p, index, *shape)
            host.step(key, 0.0, reset=True, convexes=fixed + rising, weights=weights)
            steps = max(1, int(round(hold_s * H.POSE_HZ)))
            tail = max(1, min(steps, int(round(0.5 * H.POSE_HZ))))
            tail_start = steps - tail + 1
            mean_pos = [np.zeros_like(host.positions(p)) for p in range(len(host.vertices))]
            start_drift = None
            for f in range(1, steps + 1):
                host.step(key, 1 / H.POSE_HZ, convexes=fixed + rising, weights=weights)
                if f >= tail_start:
                    for p in range(len(host.vertices)):
                        mean_pos[p] += host.positions(p)
                    if f == tail_start:
                        start_drift = np.asarray(drift(host, decoded), float)
            pos = [acc / tail for acc in mean_pos]
            end_drift = np.asarray(drift(host, decoded), float)
            measured = np.maximum(end_drift, start_drift if start_drift is not None else end_drift)
            passes.append([round(float(v) * 1000, 2) for v in measured])
            scores.append(float(np.max(measured / thickness)))
            kept.append((shapes, measured, layer_record))
            if scores[-1] <= 1.0:
                break
            cur_ref = [host.reference(p)[0].copy() for p in range(len(host.vertices))]
            diff = [pos[p] - cur_ref[p] for p in range(len(host.vertices))]
            if prev_diff is not None:
                for p in range(len(host.vertices)):
                    rev = np.einsum("ij,ij->i", diff[p], prev_diff[p]) < 0.0
                    vstep[p][rev] = np.maximum(vstep[p][rev] * 0.5, 0.0625)
                    vstep[p][~rev] = np.minimum(vstep[p][~rev] * 1.1, 1.0)
            prev_diff = diff
            settled = [cur_ref[p] + vstep[p] * diff[p] for p in range(len(host.vertices))]
            shapes, layer_record = drape_shapes(decoded, key, skeleton, settled, maps, layers, body=clear,
                                                thicknesses=thickness, clear_scale=1.0)
    chosen = best_pass(scores)
    score, (shapes, measured, layer_record) = scores[chosen], kept[chosen]
    record = dict(passes=len(passes), kept_pass=chosen + 1, converged=score <= 1.0,
                  drift_mm={p["id"]: round(float(v) * 1000, 2) for p, v in zip(decoded["pieces"], measured)},
                  thickness_mm={p["id"]: round(float(t) * 1000, 2) for p, t in zip(decoded["pieces"], thickness)},
                  drift_by_pass_mm=passes, procedure=procedure, hold_s=hold_s)
    if layers is not None:
        record["layers"] = layer_record
    return shapes, record


def key_of(outfit, record):
    glb = outfit.model.glb
    skeleton = H.Skeleton.from_glb(glb)
    if "pose" in record:
        key = np.asarray(record["pose"]["matrices"], float)
        return key, {glb.node_index(n): m[None] for n, m in zip(record["pose"]["joints"], key)}
    if outfit.clips is None:
        raise ValueError(f"corrective {record['name']!r}: a key clip needs the outfit's clip manifest")
    paths = dict(M.clips(outfit.clips))
    if record["clip"] not in paths:
        raise ValueError(f"corrective {record['name']!r}: no clip {record['clip']!r} in {outfit.clips}")
    worlds = M.clip_worlds(glb, M.load(paths[record["clip"]]), [float(record["t"])])
    return skeleton.pose({n: m[0] for n, m in worlds.items()}), worlds


def played_on(outfit, name):
    paths = outfit.clip_paths()
    return {clip: paths[clip] for clip, entry in outfit.clip_entries().items()
            if entry.get("game", {}).get("corrective") == name and clip in paths}


def _bake_cache_key(outfit, sc, request):
    clips = dict(played_on(outfit, request["name"]))
    if "clip" in request:
        clips[request["clip"]] = dict(outfit.clip_paths())[request["clip"]]
    return json.loads(json.dumps(dict(
        pieces_sha256=state_digest(sc.pieces),
        colliders_sha256=_file_sha256(outfit.colliders),
        clips_sha256={c: _file_sha256(p) for c, p in sorted(clips.items())},
        request={k: v for k, v in request.items() if k != "name"},
    )))


def layer_frames(outfit, sc, name, worlds):
    glb, ibm = outfit.model.glb, sc.inverse_bind_matrices()
    frames = [M.skin_matrices(glb, sc.joint_names, ibm, worlds)]
    for _, path in sorted(played_on(outfit, name).items()):
        animation = M.load(path)
        frames.append(M.skin_matrices(glb, sc.joint_names, ibm, M.clip_worlds(glb, animation, animation.key_times())))
    return np.concatenate(frames)


def resolve(outfit, pieces, records, request, committed):
    """Resolve one declared corrective: reuse cached deltas if minimal key matches, otherwise bake to convergence."""
    name = request["name"]
    for p in pieces:
        p.correctives[name] = (np.zeros_like(p.x), np.zeros_like(p.x), np.column_stack([p.d, p.R]))
    sc = outfit.sidecar(pieces, records + [dict(name=name)])
    key = _bake_cache_key(outfit, sc, request)
    previous = next((c for c in committed.correctives if c["name"] == name), None) if committed else None
    if previous is not None and previous.get("key") == key and [p.id for p in committed.pieces] == [p.id for p in pieces]:
        for p in pieces:
            p.correctives[name] = tuple(a.astype(float) for a in committed.piece(p.id).correctives[name])
        return previous
    model, glb = outfit.model, outfit.model.glb
    skeleton = H.Skeleton.from_glb(glb)
    source = (dict(clip=request["clip"], t=request["t"]) if "clip" in request
              else dict(pose=dict(joints=skeleton.names, matrices=request["pose"]["matrices"])))
    key_pose, worlds = key_of(outfit, dict(name=name, **source))
    convexes = [np.asarray(c, float).reshape(-1, 4) for c in request["convexes"]]
    blob = outfit_blob(outfit, sc)
    body = posed_body(outfit.body, glb, model.joints, worlds)
    thicknesses = [outfit.fabrics[p.fabric]["thickness"] for p in sc.pieces]

    def maps(piece, points):
        return outfit.backstop_at(pieces[piece], points, body)

    layers = LayerRoom(sc, outfit.layer_rules, outfit.body, thicknesses, layer_frames(outfit, sc, name, worlds)) if outfit.layer_rules else None
    shapes, record = bake(blob, sc.corrective_names.index(name), skeleton, H.rest_pose(glb, skeleton), key_pose, convexes,
                          maps, thicknesses, max_passes=request["max_passes"], layers=layers, posed=body)
    if not record["converged"]:
        raise ValueError(f"corrective {name!r} did not converge in {record['passes']} passes: drift "
                         f"{record['drift_mm']} mm against fabric thickness {record['thickness_mm']} mm")
    for p, shape in zip(pieces, shapes):
        p.correctives[name] = shape
    return json.loads(json.dumps(dict(name=name, **source, convexes=request["convexes"], floor=FLOOR.tolist(), **record,
                                      key=key)))


def outfit_blob(outfit, sc):
    colliders = json.loads(outfit.colliders.read_text(encoding="utf-8"))
    return CK.cook_blob(outfit.model_path.stem, sc, outfit.model, outfit.fabrics, colliders, (0.0, 0.0))[0]


def hold(blob, index, skeleton, key, convexes, seconds, library=None):
    weights = np.zeros(len(decode(blob)["correctives"]))
    if index is not None:
        weights[index] = 1.0
    with H.Host(blob, skeleton, library) as host:
        host.step(key, 0.0, reset=True, convexes=convexes, weights=weights)
        for _ in range(int(round(seconds * H.POSE_HZ))):
            host.step(key, 1 / H.POSE_HZ, convexes=convexes, weights=weights)
        return [(host.positions(p), host.reference(p)[0]) for p in range(len(host.vertices))]


def card(outfit, sc, record, path, yaws=(0, 45, 90)):
    from PIL import Image
    from . import verify as V
    glb = outfit.model.glb
    skeleton = H.Skeleton.from_glb(glb)
    key, worlds = key_of(outfit, record)
    matrices = M.skin_matrices(glb, outfit.model.joints, glb.inverse_binds(), worlds)
    body = V.body_triangles(outfit.body, matrices[0])
    blob = outfit_blob(outfit, sc)
    convexes = [np.asarray(c, float) for c in record.get("floor", FLOOR.tolist())[:1]] + record.get("convexes", [])
    convexes = [np.asarray(c, float).reshape(-1, 4) for c in convexes]
    held = hold(blob, sc.corrective_names.index(record["name"]), skeleton, key, convexes, record.get("hold_s", 2.0))
    rows = []
    for p, (x, ref) in zip(sc.pieces, held):
        dense = np.zeros((len(p.points), len(sc.joint_names)))
        np.add.at(dense, (np.arange(len(dense))[:, None], p.joints.astype(int)), p.weights.astype(float))
        plain = M.skin_points(p.points.astype(float), dense, matrices)[0]
        moved = np.linalg.norm(p.correctives[record["name"]][0], axis=1) * 1000
        gap = np.linalg.norm(x - ref, axis=1) * 1000
        source = f"{record.get('clip', 'pose')} @ {record.get('t', '')} s"
        rows.append(V.draw_card(None, body, plain, p.faces, pins=p.r == 0, yaws=yaws,
                                title=f"{p.id}: reference at key {record['name']} ({source}), plain"))
        rows.append(V.draw_card(None, body, ref, p.faces, values=moved, low=0.0, unit="corrective mm", yaws=yaws,
                                title=f"{p.id}: corrected reference at key"))
        rows.append(V.draw_card(None, body, x, p.faces, values=gap, low=0.0, high=max(record["thickness_mm"][p.id], 1e-3),
                                unit="mm from corrected ref", yaws=yaws,
                                title=f"{p.id}: cloth after hold; drift p99 {record['drift_mm'][p.id]} mm "
                                      f"(fabric {record['thickness_mm'][p.id]} mm), {record['passes']} passes"))
    width = max(r.size[0] for r in rows)
    sheet = Image.new("RGB", (width, sum(r.size[1] for r in rows)), V.BACKGROUND)
    y = 0
    for r in rows:
        sheet.paste(r, (0, y))
        y += r.size[1]
    sheet.save(path)
    return path
