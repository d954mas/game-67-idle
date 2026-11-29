"""Verification gates (G5, G8, full-clip G11) and compact diagnostic card renderer.

Structural checks (pins/maps, seam/cut binding, look parity) run inside garment.cook. This module runs the motion
checks over clips:
- G5: forced edge strain across every clip key frame and corrective key;
- G8: layer order between outer/inner pairs across every clip key frame and corrective key;
- G11: full-duration runtime simulation via garment_host sampled at 20 Hz against a persistent MeshBvh of the posed
  closed body, checking kinematic pins (threshold 0), free vertices, face centroids, cloth-driven outer render
  vertices (threshold 0.5 * thickness), and runtime metrics (`finite`, `max_strain`, `held_depth_m`, `penetration_m`).
"""
import argparse
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import sys

import numpy as np

from . import body as B
from . import cook as CK
from . import host as H
from . import mesh as M

REST = "rest"
CORRECTIVE = "corrective:"
PER_FRAME = ("G5", "G8")
ALL_GATES = ("G5", "G8", "G11")
CHUNK = 64

BACKGROUND = (248, 247, 244)
BODY_RGB = (172, 172, 168)
CLOTH_RGB = (150, 180, 220)
WIRE_RGB = (40, 60, 110)
PIN_RGB = (20, 20, 24)
OFF_RGB = (205, 205, 200)
PLANE_RGB = (120, 60, 160)
MARK_RGB = (230, 30, 30)
INK_RGB = (24, 24, 28)
SHAPE_RGB = (200, 90, 20)
RAMP = np.array([(48, 18, 120), (40, 100, 190), (30, 170, 160), (130, 200, 80), (250, 220, 40)], float)

_WORKER_POSE = None
_WORKER_MODEL = None
_WORKER_ANIM = None


def _file_stamp(path):
    st = Path(path).stat()
    return (str(path), st.st_mtime_ns, st.st_size)


def _cached_pose(data):
    global _WORKER_POSE
    key = (_file_stamp(data.model), data.sidecar)
    if _WORKER_POSE is None or _WORKER_POSE[0] != key:
        _WORKER_POSE = (key, Pose(data))
    return _WORKER_POSE[1]


def _cached_model(path):
    global _WORKER_MODEL
    key = _file_stamp(path)
    if _WORKER_MODEL is None or _WORKER_MODEL[0] != key:
        _WORKER_MODEL = (key, M.RenderModel(path))
    return _WORKER_MODEL[1]


def _cached_anim(path):
    global _WORKER_ANIM
    key = _file_stamp(path)
    if _WORKER_ANIM is None or _WORKER_ANIM[0] != key:
        _WORKER_ANIM = (key, M.load(path))
    return _WORKER_ANIM[1]


@dataclass
class VerifyData:
    """Picklable inputs for parallel G5/G8/G11 workers."""
    sidecar: bytes
    model: str
    body: tuple  # (points, faces, weights)
    colliders: dict  # raw garment.colliders.v1 dict or None
    fabrics: dict  # {piece_id: fabric dict}
    clips: list  # [(name, path)]
    seats: dict = field(default_factory=dict)  # {clip_name: (P, 4) array}
    clip_correctives: dict = field(default_factory=dict)  # {clip_name: corrective_name}
    g11_prep: tuple = None


def clip_correctives(sc, manifest, shown_names):
    """{clip: corrective} for clips in `shown_names` whose manifest `game.corrective` is baked in `sc`."""
    if manifest is None:
        return {}
    have = set(sc.corrective_names)
    shown_set = set(shown_names)
    entries = M.clip_entries(manifest)
    return {name: entry["game"]["corrective"] for name, entry in entries.items()
            if name in shown_set and entry.get("game", {}).get("corrective") in have}


def configuration(piece, corrective):
    points, b = piece.points.astype(float), piece.b.astype(float)
    if corrective is None:
        return points, b, piece.d.astype(float), piece.R.astype(float)
    delta, turn, key = piece.correctives[corrective]
    return points + delta, b + turn, key[:, 0].astype(float), key[:, 1].astype(float)


def corrective_specs(sc, clips):
    paths = dict(clips)
    return [(CORRECTIVE + c["name"], paths.get(c.get("clip")), c) for c in sc.correctives]


class Pose:
    def __init__(self, data):
        self.data = data
        self.sc = CK.read_sidecar(data.sidecar)
        self.glb = M.load(data.model)
        self.ibm = self.sc.inverse_bind_matrices()
        self.joints = self.sc.joint_names
        self.dense = {}
        for p in self.sc.pieces:
            w = np.zeros((len(p.points), len(self.joints)))
            np.add.at(w, (np.arange(len(w))[:, None], p.joints.astype(int)), p.weights.astype(float))
            self.dense[p.id] = w

    def matrices(self, clip):
        name, path = clip[:2]
        if name == REST:
            return np.zeros(1), M.skin_matrices(self.glb, self.joints, self.ibm, M.rest_worlds(self.glb))
        if name.startswith(CORRECTIVE):
            record = clip[2]
            if "pose" in record:
                worlds = {self.glb.node_index(n): np.asarray(m, float)[None]
                          for n, m in zip(record["pose"]["joints"], record["pose"]["matrices"])}
                return np.zeros(1), M.skin_matrices(self.glb, self.joints, self.ibm, worlds)
            times = np.array([record["t"]], float)
            return times, M.skin_matrices(self.glb, self.joints, self.ibm, M.clip_worlds(self.glb, M.load(path), times))
        animation = _cached_anim(path)
        times = animation.key_times()
        if len(clip) == 4:
            times = times[clip[2]:clip[3]]
        return times, M.skin_matrices(self.glb, self.joints, self.ibm, M.clip_worlds(self.glb, animation, times))


def _record(gate, piece):
    return dict(gate=gate, piece=piece, failed=False, worst=None, frames_failed=0, frames=0, samples=0, clips={})


def _frame(record, clip, t, violation, vertices=None):
    record["frames"] += 1
    record["samples"] += int(np.size(violation))
    worst = float(np.max(violation, initial=-np.inf))
    if worst <= B.RESOLUTION:
        return
    record["failed"] = True
    record["frames_failed"] += 1
    record["clips"][clip] = max(record["clips"].get(clip, 0.0), round(worst * 1000, 1))
    if record["worst"] is None or worst * 1000 > record["worst"]["value_mm"]:
        order = np.argsort(-violation)
        bad = order[violation[order] > B.RESOLUTION][:12]
        ids = bad if vertices is None else vertices[bad]
        record["worst"] = dict(clip=clip, t=round(float(t), 4), value_mm=round(worst * 1000, 1),
                               vertices=[int(v) for v in np.asarray(ids).ravel()][:12])


def clip_gates(data, clip, gates=PER_FRAME):
    """Run G5 and/or G8 over one clip chunk or corrective key."""
    pose = _cached_pose(data)
    times, matrices = pose.matrices(clip)
    name = clip_name = clip[0]
    at_key = name.startswith(CORRECTIVE)
    corrective = name[len(CORRECTIVE):] if at_key else data.clip_correctives.get(name)
    if at_key:
        name = f"{clip[2].get('clip', 'pose')} with {corrective} at its key"
    elif corrective is not None:
        name = f"{name} with {corrective}"
    body_points, body_faces = data.body[0], data.body[1]
    out = {}
    refs, dirs, backstops = {}, {}, {}
    for p in pose.sc.pieces:
        w = pose.dense[p.id]
        points, b, d, R = configuration(p, corrective)
        backstops[p.id] = (d, R)
        refs[p.id] = M.skin_points(points, w, matrices)
        dirs[p.id] = M.skin_directions(b, w, matrices)
    if "G5" in gates:
        for p in pose.sc.pieces:
            fabric = data.fabrics[p.id]
            r = p.r.astype(float)
            pins = r == 0
            rec = out[("G5", p.id)] = _record("G5", p.id)
            e = M.edges(p.faces)
            e = e[~(pins[e[:, 0]] & pins[e[:, 1]])]
            rest = p.points.astype(float)
            length = np.linalg.norm(rest[e[:, 0]] - rest[e[:, 1]], axis=1)
            kinds = M.classify_edges(rest, p.faces, np.flatnonzero(pins))
            weft = fabric["weft_max_strain"] if fabric.get("weft_max_strain", 0) > 0 else fabric["max_edge_strain"]
            limit = np.array([fabric["max_edge_strain"] if kinds[(int(a), int(b))] == M.EDGE_WARP else weft for a, b in e])
            ref = refs[p.id]
            for k, t in enumerate(times):
                span = np.linalg.norm(ref[k][e[:, 0]] - ref[k][e[:, 1]], axis=1)
                _frame(rec, name, t, span - r[e[:, 0]] - r[e[:, 1]] - length * (1 + limit), vertices=e)
    if "G8" in gates:
        for outer_id, inner_id in pose.sc.layers:
            o, i = pose.sc.piece(outer_id), pose.sc.piece(inner_id)
            rec = out[("G8", f"{outer_id}>{inner_id}")] = _record("G8", f"{outer_id}>{inner_id}")
            hit_t, hit_face, hit_bary = B.layer_hits(o, i, body_points, body_faces)
            hit = np.flatnonzero(np.isfinite(hit_t))
            if not len(hit):
                rec["not_run"] = "no outer vertex lies over the inner piece at rest"
                continue
            corners = i.faces[hit_face[hit]]
            r_in = np.einsum("nk,nk->n", hit_bary[hit], i.r.astype(float)[corners])
            reach = np.minimum(backstops[outer_id][0], o.r.astype(float))[hit]
            moves = (reach + r_in) > 0
            need = reach + r_in + moves * (data.fabrics[outer_id]["thickness"] + data.fabrics[inner_id]["thickness"])
            for k, t in enumerate(times):
                inner_point = np.einsum("nk,nkj->nj", hit_bary[hit], refs[inner_id][k][corners])
                gap = np.einsum("nj,nj->n", inner_point - refs[outer_id][k][hit], dirs[outer_id][k][hit])
                _frame(rec, name, t, need - gap, vertices=hit)
    if at_key:
        out = {(*key, corrective): dict(rec, corrective=corrective) for key, rec in out.items()}
    elif corrective is not None:
        for rec in out.values():
            if rec["worst"]:
                rec["worst"].update(clip=clip_name, corrective=corrective)
    return out


def _g11_prepare(data, sc=None, model=None):
    if sc is None:
        sc = CK.read_sidecar(data.sidecar)
    if model is None:
        model = M.RenderModel(data.model)
    try:
        fabrics = {p.fabric: data.fabrics[p.id] for p in sc.pieces}
        blob, _ = CK.cook_blob("g11", sc, model, fabrics, data.colliders, (0.5, 0.5))
    except Exception as error:
        return None, None, str(error)

    piece_bindings = {p.id: [] for p in sc.pieces}
    v_off = 0
    for p in sc.pieces:
        kin = p.r <= 0
        sim_pts = p.points.astype(float)
        for pk, label in enumerate(model.labels):
            take = label == p.label
            if not np.any(take):
                continue
            r_pts = model.positions[pk].astype(float)
            b_obj = M.grow(model.positions[pk], model.faces[pk], take, sim_pts, p.faces, kin)
            amt = b_obj.amount(kin)
            rvs = np.flatnonzero((b_obj.triangle >= 0) & (amt >= 0.5))
            if not len(rvs):
                continue
            r_nrms = M.vertex_normals(r_pts, model.faces[pk])
            tris = p.faces[b_obj.triangle[rvs]]
            tri_pts = sim_pts[tris]
            fns = np.cross(tri_pts[:, 1] - tri_pts[:, 0], tri_pts[:, 2] - tri_pts[:, 0])
            fns /= np.maximum(np.linalg.norm(fns, axis=1, keepdims=True), 1e-12)
            bases = (b_obj.bary[rvs, :, None] * tri_pts).sum(axis=1)
            h_rest = np.einsum("ij,ij->i", r_pts[rvs] - bases, fns)
            dot_n = np.einsum("ij,ij->i", r_nrms[rvs], fns)
            rvs = rvs[~((dot_n < 0.0) & (h_rest < 0.0))]
            if not len(rvs):
                continue
            rows = np.zeros((len(model.positions[pk]), 4), dtype=np.uint16)
            drivers = np.empty(len(rvs), dtype=np.int64)
            for idx_r, rv in enumerate(rvs):
                tri = p.faces[b_obj.triangle[rv]]
                bw = b_obj.bary[rv]
                rows[rv] = M.pack(int(tri[0]) + v_off + 1, int(tri[1]) + v_off + 1, int(tri[2]) + v_off + 1,
                                  bw[0], bw[1], bw[2], float(amt[rv]))
                drivers[idx_r] = int(tri[int(np.argmax(bw))])
            piece_bindings[p.id].append((pk, rvs, rows, drivers))
        v_off += len(p.points)
    return blob, piece_bindings, None


def g11_clip(data, clip):
    """Full-clip G11: step garment_host over the entire clip duration at 60 Hz, sampling at 20 Hz (step=3) with a
    persistent MeshBvh per sampled frame. Checks kinematic pins (threshold 0), free vertices, face centroids,
    cloth-driven outer render vertices (threshold 0.5 * thickness), and runtime metrics (`finite`, `max_strain`,
    `held_depth_m`, `penetration_m`)."""
    sc = CK.read_sidecar(data.sidecar)
    model = _cached_model(data.model)
    body_points, body_faces, body_weights = data.body
    out = {("G11", p.id): dict(_record("G11", p.id), metrics=dict(finite=True, max_strain=0.0, held_depth_mm=0.0,
                                                                  penetration_mm=0.0)) for p in sc.pieces}
    blob, piece_bindings, prep_err = data.g11_prep if data.g11_prep is not None else _g11_prepare(data, sc, model)
    if prep_err is not None:
        for rec in out.values():
            rec["not_run"] = f"garment_host unavailable: {prep_err}"
        return out
    try:
        skel = H.Skeleton.from_glb(model.glb)
        runtime = H.Host(blob, skel)
    except Exception as error:
        for rec in out.values():
            rec["not_run"] = f"garment_host unavailable: {error}"
        return out

    name, path = clip[:2]
    corr_name = data.clip_correctives.get(name)
    weights = None
    if corr_name is not None and runtime.corrective_count > 0:
        weights = np.zeros(runtime.corrective_count, np.float32)
        weights[sc.corrective_names.index(corr_name)] = 1.0
    convexes = [data.seats[name]] if name in data.seats else []
    dt = 1.0 / 60.0
    ibm = sc.inverse_bind_matrices()
    joints = sc.joint_names

    try:
        if name == REST:
            n_frames, sample_fs = 0, {0}
            times = np.array([0.0], dtype=float)
            all_worlds = M.rest_worlds(model.glb)
        else:
            anim = M.load(path)
            dur = float(anim.duration(0))
            if name in data.seats:
                n_frames = max(180, int(round(dur * 60.0)))
                loops = True
                sample_fs = set(range(30, n_frames, 3)) | {n_frames}
            else:
                w01 = M.clip_worlds(model.glb, anim, np.array([0.0, dur]))
                jump = max((float(np.linalg.norm(w01[ni][1, :3, 3] - w01[ni][0, :3, 3])) for ni in w01), default=0.0)
                loops = jump <= 0.05
                n_frames = max(60, int(round(dur * 60.0)) + 18) if loops else max(1, int(round(dur * 60.0)))
                sample_fs = set(range(3, n_frames, 3)) | {n_frames}
            fs = np.arange(n_frames + 1, dtype=float)
            if dur <= 0.0:
                times = np.zeros(n_frames + 1, dtype=float)
            elif loops:
                times = np.where(fs > 0, (fs * dt) % dur, 0.0)
            else:
                times = np.where(fs > 0, np.minimum(fs * dt, dur), 0.0)
            all_worlds = M.clip_worlds(model.glb, anim, times)

        all_poses = np.stack([all_worlds[n] for n in skel.nodes], axis=1)
        sample_list = sorted(sample_fs)
        sample_worlds = {n: w[sample_list] for n, w in all_worlds.items()}
        sample_sm = M.skin_matrices(model.glb, joints, ibm, sample_worlds)
        sample_body = M.skin_points(body_points, body_weights, sample_sm)
        sample_pos = {f: idx for idx, f in enumerate(sample_list)}

        for f in range(n_frames + 1):
            t = float(times[f])
            is_sample = f in sample_pos
            runtime.step(all_poses[f], dt=dt, reset=(f == 0), convexes=convexes, weights=weights, render=is_sample,
                         measure=is_sample)
            if not is_sample:
                continue
            mt = runtime.metrics()
            s_idx = sample_pos[f]
            sm = sample_sm[s_idx:s_idx + 1]
            b_pts = sample_body[s_idx]
            recs = runtime.records()
            sk_cache = {}
            with H.MeshBvh(b_pts, body_faces) as bvh:
                for pi, p in enumerate(sc.pieces):
                    rec = out[("G11", p.id)]
                    rec["metrics"]["finite"] = rec["metrics"]["finite"] and bool(mt["finite"] >= 0.5)
                    rec["metrics"]["max_strain"] = max(rec["metrics"]["max_strain"], round(float(mt["max_strain"]), 4))
                    rec["metrics"]["held_depth_mm"] = max(rec["metrics"]["held_depth_mm"], round(float(mt["held_depth_m"]) * 1000, 2))
                    rec["metrics"]["penetration_mm"] = max(rec["metrics"]["penetration_mm"], round(float(mt["penetration_m"]) * 1000, 2))
                    if mt["finite"] < 0.5:
                        rec["failed"] = True
                        rec["frames_failed"] += 1
                        continue
                    limit = 0.5 * float(data.fabrics[p.id]["thickness"])
                    xs = runtime.positions(pi)
                    pin_ids = np.flatnonzero(p.r == 0)
                    free_ids = np.flatnonzero(p.r > 0)
                    viol_parts, drv_parts = [], []
                    if len(pin_ids):
                        # Kinematic pins follow skinning with no collider push-out; any depth inside the body fails.
                        pin_pen = bvh.body_penetration(xs[pin_ids], 0.0)
                        viol_parts.append(pin_pen)
                        drv_parts.append(pin_ids)
                    pts_list, free_drv = [], []
                    if len(free_ids):
                        pts_list.append(xs[free_ids])
                        free_drv.append(free_ids)
                    free_face = (p.r[p.faces] > 0).any(axis=1)
                    if np.any(free_face):
                        ff = p.faces[free_face]
                        pts_list.append(xs[ff].mean(axis=1))
                        free_drv.append(ff[:, 0])
                    for pk, rvs, rows, drivers in piece_bindings[p.id]:
                        if pk not in sk_cache:
                            sk_cache[pk] = M.skin_points(model.positions[pk], model.weights(pk), sm)[0]
                        rp = H.render_positions(sk_cache[pk], model.positions[pk], rows, recs)
                        pts_list.append(rp[rvs])
                        free_drv.append(drivers)
                    if pts_list:
                        all_pts = np.concatenate(pts_list, axis=0)
                        pen = bvh.body_penetration(all_pts, limit)
                        viol_parts.append(np.where(pen > limit, pen - limit, 0.0))
                        drv_parts.append(np.concatenate(free_drv, axis=0))
                    if viol_parts:
                        _frame(rec, name, t, np.concatenate(viol_parts), vertices=np.concatenate(drv_parts))
    finally:
        runtime.close()
    if corr_name is not None:
        for rec in out.values():
            if rec["worst"]:
                rec["worst"].update(clip=name, corrective=corr_name)
    return out


def merge(records):
    out = {}
    for part in records:
        for key, rec in part.items():
            if key not in out:
                copied = dict(rec, clips=dict(rec["clips"]))
                if "metrics" in rec:
                    copied["metrics"] = dict(rec["metrics"])
                out[key] = copied
                continue
            acc = out[key]
            acc["frames"] += rec["frames"]
            acc["samples"] += rec.get("samples", 0)
            acc["frames_failed"] += rec["frames_failed"]
            acc["failed"] |= rec["failed"]
            acc["clips"].update(rec["clips"])
            if rec.get("not_run") and not acc.get("not_run"):
                acc["not_run"] = rec["not_run"]
            if rec["worst"] and (acc["worst"] is None or rec["worst"]["value_mm"] > acc["worst"]["value_mm"]):
                acc["worst"] = rec["worst"]
            if "metrics" in rec:
                am, rm = acc["metrics"], rec["metrics"]
                am["finite"] = am["finite"] and rm["finite"]
                for k in ("max_strain", "held_depth_mm", "penetration_mm"):
                    am[k] = max(am[k], rm[k])
    return out


def verify(data, wanted=ALL_GATES, clip_names=None, workers=None):
    """Run requested gates (G5, G8, G11) over `VerifyData` and return finalized finding dicts."""
    sc = CK.read_sidecar(data.sidecar)
    known = {c[0] for c in data.clips}
    if clip_names is not None and set(clip_names) - known:
        raise ValueError(f"unknown clips {sorted(set(clip_names) - known)}; outfit clips: {sorted(known - {REST})}")
    wanted = set(wanted)
    findings = []
    per_frame = tuple(g for g in PER_FRAME if g in wanted)
    if per_frame:
        clips = []
        for c in data.clips:
            if clip_names is not None and c[0] not in clip_names and c[0] != REST:
                continue
            frames = 1 if c[0] == REST else len(M.load(c[1]).key_times())
            clips += [c] if c[0] == REST else [(*c, s, s + CHUNK) for s in range(0, frames, CHUNK)]
        clips += [c for c in corrective_specs(sc, data.clips)
                  if clip_names is None or c[2].get("clip") in clip_names or "pose" in c[2]]
        n_workers = workers or min(4, os.cpu_count() or 1)
        if n_workers <= 1 or len(clips) <= 1:
            parts = [clip_gates(data, c, per_frame) for c in clips]
        else:
            with ProcessPoolExecutor(max_workers=n_workers) as pool:
                parts = list(pool.map(clip_gates, [data] * len(clips), clips, [per_frame] * len(clips)))
        findings += list(merge(parts).values())
    if "G11" in wanted:
        rt_clips = [c for c in data.clips if clip_names is None or c[0] in clip_names or c[0] == REST]
        model = M.RenderModel(data.model)
        data.g11_prep = _g11_prepare(data, sc, model)
        try:
            n_workers = workers or min(4, os.cpu_count() or 1)
            if n_workers <= 1 or len(rt_clips) <= 1:
                rt_parts = [g11_clip(data, c) for c in rt_clips]
            else:
                with ProcessPoolExecutor(max_workers=n_workers) as pool:
                    rt_parts = list(pool.map(g11_clip, [data] * len(rt_clips), rt_clips))
        finally:
            data.g11_prep = None
        findings += list(merge(rt_parts).values())
    for f in findings:
        if not f.get("samples"):
            f["not_run"] = f.get("not_run") or "nothing to measure"
        if f.get("not_run"):
            f["failed"] = True
    return findings


# ---------------------------------------------------------------------------
# Compact diagnostic card renderer
# ---------------------------------------------------------------------------

def camera(yaw_deg, pitch_deg=12.0):
    a, p = -np.deg2rad(yaw_deg), np.deg2rad(pitch_deg)
    right = np.array([np.cos(a), 0.0, -np.sin(a)])
    forward = np.array([np.sin(a), 0.0, np.cos(a)])
    toward = forward * np.cos(p) + np.array([0.0, 1.0, 0.0]) * np.sin(p)
    return right, np.cross(toward, right), toward


def _font(size):
    from PIL import ImageFont
    for name in ("arial.ttf", "DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            continue
    return ImageFont.load_default()


def heat(values, low, high):
    t = np.clip((np.asarray(values, float) - low) / max(high - low, 1e-12), 0, 1) * (len(RAMP) - 1)
    k = np.minimum(t.astype(int), len(RAMP) - 2)
    u = (t - k)[:, None]
    return (1 - u) * RAMP[k] + u * RAMP[k + 1]


def _project(points, right, up, bounds, scale, height):
    x0, _, y0, _ = bounds
    return np.stack([(points @ right - x0) * scale, height - (points @ up - y0) * scale], axis=-1)


def _panel(size, yaw, pitch, bounds, scale, body, cloth, cloth_rgb, wire, dots, arrows, shapes, labels):
    from PIL import Image, ImageDraw
    right, up, toward = camera(yaw, pitch)
    light = -0.35 * right + 0.55 * up + 0.75 * toward
    light /= np.linalg.norm(light)
    image = Image.new("RGB", size, BACKGROUND)
    draw = ImageDraw.Draw(image)
    height = size[1]
    tris, rgb, outline = [], [], []
    for triangles, colours, edge in ((body, np.tile(BODY_RGB, (len(body), 1)), None), (cloth, cloth_rgb, wire)):
        if not len(triangles):
            continue
        n = np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])
        n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12)
        lit = 0.45 + 0.55 * np.abs(n @ light)
        lit = np.where(n @ toward >= 0, lit, 0.6 * lit)
        tris.append(triangles)
        rgb.append(np.clip(lit[:, None] * colours, 0, 255).astype(int))
        outline += [edge] * len(triangles)
    if tris:
        tris, rgb = np.concatenate(tris), np.concatenate(rgb)
        pixels = _project(tris, right, up, bounds, scale, height)
        for i in np.argsort(tris.mean(1) @ toward):
            draw.polygon([tuple(v) for v in pixels[i]], fill=tuple(rgb[i]), outline=outline[i])
    for centre, radius in shapes.get("spheres", []):
        (x, y), = _project(np.asarray(centre)[None], right, up, bounds, scale, height)
        draw.ellipse([x - radius * scale, y - radius * scale, x + radius * scale, y + radius * scale], outline=SHAPE_RGB, width=2)
    for (ca, ra), (cb, rb) in shapes.get("cones", []):
        (xa, ya), (xb, yb) = _project(np.array([ca, cb]), right, up, bounds, scale, height)
        axis = np.array([xb - xa, yb - ya])
        side = np.array([-axis[1], axis[0]]) / max(np.linalg.norm(axis), 1e-9)
        for s in (-1, 1):
            draw.line([tuple(np.array([xa, ya]) + s * side * ra * scale), tuple(np.array([xb, yb]) + s * side * rb * scale)],
                      fill=SHAPE_RGB, width=2)
    if arrows is not None:
        colour = arrows[2] if len(arrows) > 2 else MARK_RGB
        start, end = (_project(a, right, up, bounds, scale, height) for a in arrows[:2])
        for a, b in zip(start, end):
            draw.line([tuple(a), tuple(b)], fill=colour, width=1)
    for points, colour, r in dots:
        for x, y in _project(np.asarray(points, float).reshape(-1, 3), right, up, bounds, scale, height):
            draw.ellipse([x - r, y - r, x + r, y + r], fill=colour)
    font = _font(13)
    for point, text in labels:
        (x, y), = _project(np.asarray(point)[None], right, up, bounds, scale, height)
        draw.text((x + 5, y - 7), text, font=font, fill=MARK_RGB)
    return image


def _wrap(line, font, width):
    words, out = line.split(" "), [""]
    for word in words:
        trial = f"{out[-1]} {word}".strip()
        if font.getlength(trial) <= width or not out[-1]:
            out[-1] = trial
        else:
            out.append("    " + word)
    return out


def draw_card(path, body, points, faces, *, values=None, low=None, high=None, unit="", special=None, pins=None,
              marks=(), arrows=None, shapes=None, title="", lines=(), yaws=(0, 90, 180), pitch=12.0, panel_px=(420, 620)):
    from PIL import Image, ImageDraw
    points = np.asarray(points, float)
    faces = np.asarray(faces, np.int64)
    body = np.asarray(body, float).reshape(-1, 3, 3)
    rgb = np.tile(np.asarray(CLOTH_RGB, float), (len(points), 1))
    legend, clipped = None, False
    if values is not None:
        values = np.asarray(values, float)
        plain = np.isfinite(values)
        for mask, _ in (special or {}).values():
            plain &= ~np.asarray(mask, bool)
        low = float(np.min(values[plain])) if low is None and plain.any() else (low or 0.0)
        high = float(np.max(values[plain])) if high is None and plain.any() else (high or 1.0)
        rgb[plain] = heat(values[plain], low, high)
        legend = (low, high)
        clipped = bool(np.any(values[plain] > high))
    for mask, colour in (special or {}).values():
        rgb[np.asarray(mask, bool)] = colour
    face_rgb = rgb[faces].mean(1)
    everything = np.concatenate([body.reshape(-1, 3), points])
    marks = np.asarray(marks, int).ravel()
    dots = []
    if pins is not None and np.any(pins):
        dots.append((points[np.asarray(pins, bool)], PIN_RGB, 2))
    if len(marks):
        dots.append((points[marks], MARK_RGB, 4))
    labels = [(points[m], str(m)) for m in marks[:16]]
    w, h = panel_px
    panels = []
    for yaw in yaws:
        right, up, _ = camera(yaw, pitch)
        x, y = everything @ right, everything @ up
        bounds = (x.min() - 0.03, x.max() + 0.03, y.min() - 0.03, y.max() + 0.03)
        scale = min(w / (bounds[1] - bounds[0]), h / (bounds[3] - bounds[2]))
        size = (int((bounds[1] - bounds[0]) * scale), int((bounds[3] - bounds[2]) * scale))
        panels.append((yaw, _panel(size, yaw, pitch, bounds, scale, body, points[faces], face_rgb, WIRE_RGB, dots,
                                   arrows, shapes or {}, labels)))
    font = _font(15)
    width = max(sum(p.size[0] for _, p in panels), 720)
    text = [piece for line in [title] + list(lines) for piece in _wrap(line, font, width - 16)]
    legend_h = 44 if legend or special else 0
    height = max(p.size[1] for _, p in panels)
    sheet = Image.new("RGB", (width, height + legend_h + 20 * len(text) + 10), BACKGROUND)
    d = ImageDraw.Draw(sheet)
    x = 0
    for yaw, panel in panels:
        sheet.paste(panel, (x, 0))
        d.text((x + 6, 4), f"yaw {yaw}", font=font, fill=INK_RGB)
        x += panel.size[0]
    y = height + 6
    cursor = 10
    if legend:
        low, high = legend
        bar = heat(np.linspace(low, high, 240), low, high).astype(int)
        for i, c in enumerate(bar):
            d.line([(cursor + i, y), (cursor + i, y + 14)], fill=tuple(c))
        for k in range(5):
            v = low + (high - low) * k / 4
            label = f"{v:.3g}" + ("+" if k == 4 and clipped else "")
            d.text((cursor + 60 * k - 6, y + 16), label, font=_font(12), fill=INK_RGB)
        cursor += 252
        d.text((cursor, y), unit, font=font, fill=INK_RGB)
        cursor += int(font.getlength(unit)) + 24
    for name, (mask, colour) in (special or {}).items():
        label = f"{name} ({int(np.sum(mask))})"
        d.rectangle([cursor, y, cursor + 14, y + 14], fill=colour)
        d.text((cursor + 18, y), label, font=font, fill=INK_RGB)
        cursor += 18 + int(font.getlength(label)) + 18
    y += legend_h
    for i, line in enumerate(text):
        d.text((8, y + 20 * i), line, font=font, fill=INK_RGB)
    if path:
        sheet.save(path)
    return sheet


def body_triangles(body, matrices=None):
    if matrices is None:
        return body.points[body.faces]
    return M.skin_points(body.points, body.weights, matrices[None])[0][body.faces]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sidecar", type=Path, required=True)
    parser.add_argument("--model", type=Path, required=True)
    parser.add_argument("--body", type=Path, required=True)
    parser.add_argument("--fabrics", type=Path, required=True)
    parser.add_argument("--colliders", type=Path)
    parser.add_argument("--clips", type=Path)
    parser.add_argument("--shown", help="comma-separated clip names to verify (default: all manifest clips)")
    parser.add_argument("--gates", default=",".join(ALL_GATES))
    parser.add_argument("--filter-clips", help="comma-separated subset of shown clips")
    parser.add_argument("--workers", type=int, default=2)
    args = parser.parse_args(argv)
    from .outfit import load_body
    sidecar_bytes = args.sidecar.read_bytes()
    sc = CK.read_sidecar(sidecar_bytes)
    model = M.RenderModel(args.model)
    body = load_body(model, args.body)
    fabrics_doc = json.loads(args.fabrics.read_text(encoding="utf-8"))["fabrics"]
    fabrics = {p.id: fabrics_doc[p.fabric] for p in sc.pieces}
    colliders = json.loads(args.colliders.read_text(encoding="utf-8")) if args.colliders else None
    if args.clips:
        shown_names = args.shown.split(",") if args.shown else [n for n, _ in M.clips(args.clips)]
        clips = [(REST, None)] + M.shown(args.clips, shown_names)
        corr = clip_correctives(sc, args.clips, shown_names)
    else:
        clips, corr = [(REST, None)], {}
    data = VerifyData(sidecar=sidecar_bytes, model=str(model.path), body=(body.points, body.faces, body.weights),
                      colliders=colliders, fabrics=fabrics, clips=clips, clip_correctives=corr)
    findings = verify(data, args.gates.split(","), args.filter_clips.split(",") if args.filter_clips else None,
                      args.workers)
    for f in findings:
        print(json.dumps(f))
    failed = [f for f in findings if f.get("failed")]
    print(f"{args.sidecar.name}: {len(failed)} failures out of {len(findings)} findings", file=sys.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
