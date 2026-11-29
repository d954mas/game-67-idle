"""Fit an outfit's body shapes (garment.colliders.fit) on the body its script declares and the sidecar it builds, over
the outfit's clips, and write the set (garment.colliders.v1).

    python features/garment-cloth/tools/garment/fit_colliders.py content/garments/<outfit>.py <segments.json> <out.json>

The script runs into scratch first (as check.py does, without its correctives, which are baked on these colliders),
so the fit sees the sim meshes and maps of the stage it builds;
the segments are the rig's body segments (joint pairs); the clips are those the game can show the outfit in
(`Outfit.shown`). Every reference sample that fails G4 is G4's, not a shape's.
The fit needs the declared complete body; the set's asset record (`<out>.provenance.json`) is written beside it and
inherits origin and license from the body's own record."""
import hashlib
import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from garment import build as Bd, check, colliders as C, gates as G  # noqa: E402
from garment.sidecar import read  # noqa: E402


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) != 3:
        raise SystemExit(__doc__)
    script, segments_path, out = (Path(a) for a in argv)
    # The maps alone: the correctives are baked on the colliders this fit makes.
    outfit, data = check.build(script.resolve(), correctives=False)
    sc = read(data)
    if not outfit.body.complete:
        raise SystemExit(f"{script}: the fit needs the outfit's declared complete body (B.3); the script builds on the "
                         f"fallback body {sc.build['body']}")
    body_file = outfit.root / sc.build["body"]
    Bd.source_record(body_file)
    rig = C.Rig.from_glb(outfit.model.glb)
    pieces = []
    # Every free vertex that is not capped by an outer layer can raise its max distance r in room() to clear full
    # anatomical colliders; keep pins (r = 0) and directly covered inner vertices exact, and bound grazed inner corners
    # by the exact G8 barycentric headroom left under the outer layer.
    by_id = {p.id: p for p in sc.pieces}
    r_ceil = {p.id: np.full(len(p.points), 0.25, float) for p in sc.pieces}
    body_tuple = (outfit.body.points, outfit.body.faces)
    from garment import sim as S
    for outer_id, inner_id in sc.layers:
        if outer_id in by_id and inner_id in by_id:
            outer_p, inner_p = by_id[outer_id], by_id[inner_id]
            ceil = r_ceil[inner_id]
            r_in = inner_p.r.astype(float)
            # Inner vertices whose own outward ray hits the outer piece are directly covered by it.
            t_in = S.ray_hits(inner_p.points.astype(float), -inner_p.b.astype(float),
                              outer_p.points.astype(float), outer_p.faces)[0]
            direct = np.isfinite(t_in)
            ceil[direct] = np.minimum(ceil[direct], r_in[direct])
            t_hit, face, bary = G.layer_hits(outer_p, inner_p, body_tuple)
            t_sum = float(outfit.fabrics[outer_p.fabric]["thickness"] + outfit.fabrics[inner_p.fabric]["thickness"])
            reach_o = np.minimum(outer_p.d.astype(float), outer_p.r.astype(float))
            # Exact per-corner G8 headroom: corners substantially under an outer ray (w >= 0.25) keep their authored r
            # (since narrowest-clip gaps cap them tightly), while lightly grazed corners at the outer hem grow up to
            # (budget - other_bw_r) / w without violating G8.
            for v in np.flatnonzero(np.isfinite(t_hit) & (face >= 0)):
                corners = inner_p.faces[face[v]]
                bw = bary[v]
                budget = max(float(t_hit[v] - t_sum - reach_o[v]), 0.0)
                total_r = float(np.dot(bw, r_in[corners]))
                for c, w in zip(corners, bw):
                    if w >= 0.25:
                        ceil[c] = min(ceil[c], float(r_in[c]))
                    elif w > 1e-12 and r_in[c] > 0.0:
                        other = total_r - float(w) * float(r_in[c])
                        headroom = max(0.0, (budget - other) / float(w))
                        ceil[c] = min(ceil[c], headroom)
    raw_pieces = []
    for p, authored in zip(sc.pieces, outfit.pieces):
        w = np.zeros((len(p.points), len(rig.joints)))
        np.add.at(w, (np.arange(len(w))[:, None], p.joints.astype(int)), p.weights.astype(float))
        r_raw = p.r.astype(float)
        r_fit = np.where(r_raw > 0.0, np.maximum(r_raw, r_ceil[p.id]), r_raw)
        raw_pieces.append(C.Piece(p.id, p.points.astype(float), p.faces, r_raw, w, authored.thickness))
        pieces.append(C.Piece(p.id, p.points.astype(float), p.faces, r_fit, w, authored.thickness))
    # For clips with a seat or a corrective (matching G7 in gates.py), keep the piece's authored r (room() does not
    # expand seated clips) and use the committed corrective reference when present.
    clip_pieces = {}
    seats = {k: np.asarray(v, float).reshape(-1, 4) for k, v in sc.check.get("seats", {}).items()}
    for cname in seats:
        clip_pieces[cname] = list(raw_pieces)
    committed_path = outfit.sidecar_path()
    if committed_path.is_file() and outfit.clips is not None:
        committed = read(committed_path.read_bytes())
        by_clip = G.clip_correctives(committed, outfit.clips)
        c_by_id = {p.id: p for p in committed.pieces}
        if by_clip and all(p.id in c_by_id and len(c_by_id[p.id].points) == len(p.rest) for p in raw_pieces):
            for clip_name, corr_name in by_clip.items():
                clip_pieces[clip_name] = [
                    C.Piece(p.id, p.rest + c_by_id[p.id].correctives[corr_name][0].astype(float),
                            p.faces, p.r, p.weights, p.thickness)
                    for p in raw_pieces
                ]
    # The clips the game can show the outfit in: the fit holds no reference it never shows.
    clips = C.clip_poses(outfit.model.glb, rig.joints, list(outfit.clip_paths().items()))
    # Keep seated colliders clear of every seat convex by the G10 double-thickness cloth gap so a round cone cannot
    # balloon below the body into a seat and prevent seated equilibrium.
    extra = None
    if seats:
        from garment import model as M
        seat_gap_v = G.seat_gap(outfit.body, sc, {p.id: outfit.fabrics[p.fabric] for p in sc.pieces})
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
                        # Enforce the G10 double-thickness gap only against upward-facing seat tops (where cloth is
                        # sandwiched between body and seat); vertical stool/chair sides must not shrink calves.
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
    segments = C.segments_from(json.loads(segments_path.read_text(encoding="utf-8")))
    # Respect gate G6 when relaxing free vertices: if a vertex's reference crosses to the far side of a limb segment
    # in any non-seated clip, its r must stay below its rest reach to that limb (otherwise raising r in room() to clear
    # a fuller cone pulls the vertex into G6's Limb.near set).
    owner = C.belonging(outfit.body, rig, segments)
    non_seated = [(n, mats) for n, _, mats in clips if n != C.REST and n not in seats]
    if non_seated:
        from garment import model as M
        for k, seg in enumerate(segments):
            mine = owner == k
            if mine.sum() < 2:
                continue
            ja, jb = rig.position(seg.joints[0]), rig.position(seg.joints[1])
            whole = C.cover(outfit.body.points[mine], ja, jb)
            j_idx = rig.index(seg.joints[0])
            for p_fit, p_raw in zip(pieces, raw_pieces):
                free = p_raw.r > 0.0
                if not np.any(free):
                    continue
                reach0 = C.round_cone_distance(p_fit.rest, whole.a, whole.b,
                                               whole.ra + p_fit.thickness, whole.rb + p_fit.thickness)
                offset0, beside0 = G.Limb._offset(p_fit.rest, whole.a, whole.b)
                cand = free & beside0 & (reach0 < p_fit.r)
                if not np.any(cand):
                    continue
                side0 = offset0 / np.maximum(np.linalg.norm(offset0, axis=1, keepdims=True), 1e-12)
                crossed = np.zeros(len(p_fit.rest), bool)
                for _, mats in non_seated:
                    ref = M.skin_points(p_fit.rest[cand], p_fit.weights[cand], mats)
                    A = mats[:, j_idx]
                    ca = np.einsum("nij,j->ni", A[:, :3, :3], whole.a) + A[:, :3, 3]
                    cb = np.einsum("nij,j->ni", A[:, :3, :3], whole.b) + A[:, :3, 3]
                    ab = cb - ca
                    len2 = np.sum(ab * ab, axis=1)
                    valid = len2 > 1e-12
                    R = A[:, :3, :3] / np.maximum(np.linalg.norm(A[:, :3, :3], axis=1, keepdims=True), 1e-12)
                    u = np.einsum("nvk,nk->nv", ref - ca[:, None, :], ab) / np.where(valid, len2, 1.0)[:, None]
                    beside = valid[:, None] & (u > 0.0) & (u < 1.0)
                    u_clip = np.clip(u, 0.0, 1.0)
                    off = ref - (ca[:, None, :] + u_clip[..., None] * ab[:, None, :])
                    local_off = np.einsum("nvk,nkj->nvj", off, R)
                    depth = -np.einsum("nvj,vj->nv", local_off, side0[cand])
                    rad = whole.ra + u_clip * (whole.rb - whole.ra) + p_fit.thickness
                    rest_dist2 = np.einsum("nvk,nvk->nv", off, off) + rad * rad + 2.0 * depth * rad
                    trapped = rest_dist2 > (p_fit.r[cand] * p_fit.r[cand])[None, :]
                    crossed[cand] |= np.any(beside & (depth > 1e-4) & trapped, axis=0)
                if np.any(crossed):
                    # Leave 1 mm safety margin below rest_reach so room() never trips G6, without shrinking below raw r.
                    cap = np.maximum(reach0 - 1e-3, p_raw.r)
                    p_fit.r[crossed] = np.minimum(p_fit.r[crossed], cap[crossed])
    g4 = C.g4_failing(outfit.body, pieces, clips, clip_pieces or None)
    shapes = C.fit(outfit.body, rig, segments, pieces, clips, g4, clip_pieces or None, extra=extra)
    C.write(out, shapes, C.sha256(body_file))
    Bd.write_record(out, outfit.root if out.resolve().is_relative_to(outfit.root) else out.parent,
                    what="The outfit's body shapes for garment-cloth (garment.colliders.v1): spheres on body joints in rest "
                         "model space and the round cones joining them, fitted by garment.colliders.fit.",
                    producer="features/garment-cloth/tools/garment/fit_colliders.py",
                    rebuild=f"python features/garment-cloth/tools/garment/fit_colliders.py {' '.join(argv)}", source=body_file,
                    fitted_on=dict(script=script.as_posix(), body=sc.build["body"], body_sha256=C.sha256(body_file),
                                   segments=segments_path.as_posix(), segments_sha256=C.sha256(segments_path),
                                   sidecar_sha256=hashlib.sha256(data).hexdigest(), library=Bd.LIBRARY_VERSION))
    print(f"{out}: {len(shapes.spheres)} spheres, {len(shapes.cones)} cones on {body_file.name}")


if __name__ == "__main__":
    main()
