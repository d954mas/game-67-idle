"""Authoring, cooking, binding, body proof, and verification gate tests on synthetic closed-body scenes."""
import json
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent / "tools"), str(HERE)]
from synthetic import glb, grid, tube  # noqa: E402
from garment import body as B  # noqa: E402
from garment import cook as CK  # noqa: E402
from garment import host as H  # noqa: E402
from garment import mesh as M  # noqa: E402
from garment import verify as V  # noqa: E402
from garment.outfit import Outfit, overlap  # noqa: E402

FABRIC = dict(density=0.3, stretch=1e-5, bend=200.0, drag=0.4, thickness=0.004, iterations=1, max_edge_strain=0.12,
              aero_drag=0.7, weft_stretch_scale=2.0, diag_stretch_scale=2.5, weft_bend_scale=1.3,
              weft_max_strain=0.18, friction=0.4, compression_limit=0.25)
JOINTS = ["root", "left", "right"]
BODY_R, CLOTH_R = 0.10, 0.13
COLLIDERS = dict(schema="garment.colliders.v1", body_sha256="", cones=[[0, 1]],
                 spheres=[dict(name="a", bone="root", center=[0, 0, 0], radius=0.1),
                          dict(name="b", bone="root", center=[0, 1, 0], radius=0.1)])


def lanes(n, joint):
    ids = np.zeros((n, 4), int)
    ids[:, 0] = joint
    w = np.zeros((n, 4))
    w[:, 0] = 1
    return ids, w


def closed_cylinder(radius, y0, y1, around=32, rows=41):
    points, faces = tube(0.0, radius, y0, y1, around=around, rows=rows)
    n = len(points)
    points = np.vstack([points, [[0, y0, 0], [0, y1, 0]]])
    caps = []
    for i in range(around):
        caps.append((n, i, (i + 1) % around))
        top = (rows - 1) * around
        caps.append((n + 1, top + (i + 1) % around, top + i))
    return points, np.vstack([faces, caps])


def cylinder_scene(split=False):
    body_p, body_f = closed_cylinder(BODY_R, 0.0, 1.0, around=32, rows=41)
    cloth_p, cloth_f = tube(0.0, CLOTH_R, 0.40, 0.90, around=24, rows=12)
    label = np.where(cloth_p[:, 1] < 0.899, 1.0, 0.0)
    ids, w = lanes(len(cloth_p), 0)
    ids[cloth_p[:, 1] < 0.65, 0] = 1
    prims = [("skin", body_p, body_f, *lanes(len(body_p), 0), {})]
    if split:
        band_p, band_f = tube(0.0, CLOTH_R, 0.90, 0.95, around=24, rows=2)
        prims.append(("band", band_p, band_f, *lanes(len(band_p), 0), {}))
        label = np.ones(len(cloth_p))
    prims.append(("cloth", cloth_p, cloth_f, ids, w, {"_CLOTH_PIECE": label}))
    return glb(prims, JOINTS), glb([("skin", body_p, body_f, *lanes(len(body_p), 0), {})], JOINTS)


class Scene:
    def __init__(self, split=False):
        self.dir = tempfile.TemporaryDirectory()
        self.root = Path(self.dir.name)
        model_bytes, body_bytes = cylinder_scene(split=split)
        (self.root / "model.glb").write_bytes(model_bytes)
        (self.root / "body.glb").write_bytes(body_bytes)

    def outfit(self, **kwargs):
        return Outfit(None, self.root, "model.glb", body="body.glb", fabrics={"plain": FABRIC}, **kwargs)

    def close(self):
        self.dir.cleanup()


def skirt(outfit, vertices=200):
    p = outfit.piece("skirt", 1, "plain")
    p.create("cloth", vertices)
    p.pin(p.from_render(~p.render.labelled | (p.render.height <= 0.1)))
    p.weights_transfer(p.render.surface(), nearest=4)
    p.gradient(rate=0.5, cap=0.2)
    return p


def split_sheet(n=9):
    points, faces = grid(-0.2, 0.2, 0.0, 0.4, 0.0, n, n)
    mid = n // 2
    path = [j * n + mid for j in range(mid + 1)]
    return M.cut(points, faces, path), path


def verify_data(outfit, data=None, colliders=None, seats=None):
    data = CK.write_sidecar(outfit.built()) if data is None else data
    body = outfit.body
    return V.VerifyData(sidecar=data, model=str(outfit.model_path), body=(body.points, body.faces, body.weights),
                        colliders=colliders, fabrics={p.id: FABRIC for p in outfit.pieces},
                        clips=[(V.REST, None)], seats=seats or {})


def posed(outfit, matrices):
    built = outfit.built()
    for p in built.pieces:
        p.correctives["pose"] = (np.zeros_like(p.points), np.zeros_like(p.points), np.column_stack([p.d, p.R]))
    record = dict(name="pose", pose=dict(joints=JOINTS, matrices=np.asarray(matrices, float).tolist()))
    built.correctives = [record]
    return CK.write_sidecar(built), (V.CORRECTIVE + "pose", None, record)


class TestSidecar(unittest.TestCase):
    def test_round_trip_is_byte_for_byte_with_correctives_and_plane_form(self):
        scene = Scene()
        try:
            o = scene.outfit()
            p = skirt(o)
            p.paint("R", p.f.y < 0.5, np.inf)
            built = o.built()
            q = built.piece("skirt")
            q.correctives["sit"] = (np.full_like(q.points, 0.01), np.zeros_like(q.b),
                                    np.column_stack([q.d, np.full_like(q.R, np.inf)]))
            built.correctives = [dict(name="sit", clip="sit", t=0.5)]
            raw = CK.write_sidecar(built)
            back = CK.read_sidecar(raw)
            self.assertEqual(CK.write_sidecar(back), raw)
            self.assertTrue(np.isinf(back.piece("skirt").R[q.points[:, 1] < 0.5]).all())
            self.assertTrue(np.isinf(back.piece("skirt").correctives["sit"][2][:, 1]).all())
        finally:
            scene.close()


class TestOperations(unittest.TestCase):
    def test_pin_bound_pins_split_waistband_and_satisfies_bind_validation(self):
        scene = Scene(split=True)
        try:
            o = scene.outfit()
            p = o.piece("skirt", 1, "plain")
            p.create("cloth", 200)
            added = p.pin_bound(0.05)
            self.assertGreater(added, 0)
            p.weights_transfer(p.render.surface(), nearest=4)
            p.gradient(rate=0.5, cap=0.2)
            blob, streams, report = CK.cook("test", CK.write_sidecar(o.built()), o.model, o.fabrics, COLLIDERS, (0.45, 0.35))
            self.assertGreater(len(blob), 0)
            self.assertEqual(report[0]["id"], "skirt")
            self.assertTrue(any(s is not None and s.any() for s in streams))
        finally:
            scene.close()

    def test_offset_and_plane_backstop_and_hip_gradient(self):
        scene = Scene()
        try:
            o = scene.outfit()
            p = skirt(o)
            before = p.x.copy()
            p.offset(p.f.y < 0.5, 10.0, along=(0.0, 1.0, 0.0))
            low = before[:, 1] < 0.5
            np.testing.assert_allclose(p.x[low, 1] - before[low, 1], 0.01, atol=1e-12)
            np.testing.assert_allclose(p.x[~low], before[~low], atol=1e-12)
            before2 = p.x.copy()
            p.offset_away(low, 5.0)
            self.assertGreater(np.linalg.norm(p.x[low] - before2[low], axis=1).min(), 0.004)
            p.plane_backstop(low)
            resolved = o.resolved_piece("skirt")
            np.testing.assert_array_equal(resolved.d[low], 0.0)
            self.assertTrue(np.isinf(resolved.R[low]).all())
            with self.assertRaisesRegex(ValueError, "within 15 mm"):
                p.hip_gradient(hip_joints=("root", "root"))
        finally:
            scene.close()


class TestMaps(unittest.TestCase):
    def test_backstop_and_layer_rule_and_order_independence(self):
        scene = Scene()
        try:
            o = scene.outfit()
            inner = skirt(o)
            outer = o.piece("coat", 2, "plain")
            x, f = tube(0.0, CLOTH_R + 0.003, 0.55, 0.88, around=24, rows=8)
            outer.set_mesh(x, f)
            outer.pin(outer.f.y > 0.879)
            outer.weights_transfer(M.Surface(inner.x, inner.faces, inner.w, inner.joints))
            outer.gradient(rate=0.5, cap=0.2)
            o.separate("coat", "skirt")
            o.layer("coat", "skirt")
            built_a = CK.write_sidecar(o.built())
            resolved_inner = o.resolved_piece("skirt")
            resolved_outer = o.resolved_piece("coat")
            free = ~resolved_inner.pins
            np.testing.assert_allclose(resolved_inner.R[free], BODY_R, rtol=0.1)
            gap_o, _ = overlap(resolved_outer.x, resolved_outer.faces, resolved_outer.b,
                               resolved_inner.x, resolved_inner.faces, resolved_inner.b)
            free_o = ~resolved_outer.pins & np.isfinite(gap_o)
            self.assertGreaterEqual(float(gap_o[free_o].min()), 2 * FABRIC["thickness"] - 1e-5)
            # Re-declaring overrides before vs after layer gives the same bytes.
            o2 = scene.outfit()
            in2 = skirt(o2)
            out2 = o2.piece("coat", 2, "plain")
            out2.set_mesh(x, f)
            out2.pin(out2.f.y > 0.879)
            out2.weights_transfer(M.Surface(in2.x, in2.faces, in2.w, in2.joints))
            out2.gradient(rate=0.5, cap=0.2)
            o2.layer("coat", "skirt")
            o2.separate("coat", "skirt")
            self.assertEqual(CK.write_sidecar(o2.built()), built_a)
        finally:
            scene.close()


class TestWeights(unittest.TestCase):
    def test_slit_transfer_keeps_lips_separate(self):
        (pts, faces, _), path = split_sheet(9)
        centres_x = pts[faces].mean(1)[:, 0]
        left_verts = np.unique(faces[centres_x < 0])
        w = np.zeros((len(pts), 2))
        w[:, 1] = 1.0
        w[left_verts, 0], w[left_verts, 1] = 1.0, 0.0
        src = M.Surface(pts, faces, w, ["left", "right"])
        scene = Scene()
        try:
            o = scene.outfit()
            p = o.piece("panel", 1, "plain")
            p.joints = ["left", "right"]
            p.set_mesh(pts, faces)
            p.weights_transfer(src)
            # Duplicate vertices along the open slit keep their own side's weight.
            mid_v = np.flatnonzero((np.abs(pts[:, 0]) < 1e-6) & (pts[:, 1] < 0.19))
            self.assertGreater(len(mid_v), 2)
            sides = {round(float(p.w[v, 0]), 2) for v in mid_v}
            self.assertIn(1.0, sides)
            self.assertIn(0.0, sides)
        finally:
            scene.close()


class TestFollowBody(unittest.TestCase):
    def test_follow_body_blends_folds_and_smooths_bridges(self):
        scene = Scene()
        try:
            o = scene.outfit()
            # Give the body non-zero weights on `right` so fold_joints exercises real weight transfer.
            o.body.weights[:, 0] = 0.4
            o.body.weights[:, 2] = 0.6
            p = skirt(o)
            p.follow_body(passes=50, fold_joints={"left": ("right", "left")})
            self.assertTrue(np.allclose(p.w[~p.pins, p.joint("right")], 0.0))
            self.assertGreater(float(p.w[~p.pins, p.joint("left")].mean()), 0.5)
            self.assertTrue(np.allclose(p.w.sum(1), 1.0, atol=1e-6))
            p2 = skirt(scene.outfit())
            p2.follow_body(passes=20, include_pins=True)
            self.assertTrue(np.allclose(p2.w.sum(1), 1.0, atol=1e-6))
        finally:
            scene.close()


class TestGatesAndCookValidation(unittest.TestCase):
    def test_cook_catches_g1_g2_and_g9_failures(self):
        scene = Scene()
        try:
            o = scene.outfit()
            p = skirt(o)
            # G2: unpinning seam vertices triggers bind_model validation error.
            p.unpin(p.f.all)
            p.pin(p.f.y < 0.42)
            p.paint("r", ~p.pins, 0.05)
            with self.assertRaisesRegex(ValueError, "seam render vertices"):
                CK.bind_model(o.model, o.built(), validate=True)
            # G9: look model with shifted cloth vertex is rejected by validate_look.
            look_bytes, _ = cylinder_scene()
            look_path = scene.root / "look.glb"
            look_path.write_bytes(look_bytes)
            CK.validate_look(o.model, M.RenderModel(look_path))
            look_model = M.RenderModel(look_path)
            look_model.positions[1] = look_model.positions[1] + np.array([0.05, 0.0, 0.0])
            with self.assertRaisesRegex(ValueError, "cloth region differs"):
                CK.validate_look(o.model, look_model)
        finally:
            scene.close()

    def test_g5_and_g8_catch_forced_strain_and_layer_crossing(self):
        scene = Scene()
        try:
            o = scene.outfit()
            inner = skirt(o)
            outer = o.piece("coat", 2, "plain")
            x, f = tube(0.0, CLOTH_R + 0.02, 0.55, 0.88, around=24, rows=8)
            outer.set_mesh(x, f)
            outer.pin(outer.f.y > 0.879)
            outer.weights_transfer(M.Surface(inner.x, inner.faces, inner.w, inner.joints))
            outer.gradient(rate=0.5, cap=0.2)
            o.layer("coat", "skirt")
            # Stretch lower joint `left` far downward so G5 fails on skirt while layered G8 stays clean.
            mats = np.tile(np.eye(4), (3, 1, 1))
            mats[1, 1, 3] = -0.6
            data, spec = posed(o, mats)
            res = V.clip_gates(verify_data(o, data), spec, ("G5", "G8"))
            self.assertTrue(res[("G5", "skirt", "pose")]["failed"])
            self.assertFalse(res[("G8", "coat>skirt", "pose")]["failed"])
            # Without layer room, pushing outer to 2 mm outside inner (< 2 * thickness) fails G8.
            o.layer_rules.clear()
            outer.offset(~outer.pins, -18.0)
            data2 = CK.write_sidecar(o.built())
            res2 = V.clip_gates(verify_data(o, data2), (V.REST, None), ("G8",))
            self.assertTrue(res2[("G8", "coat>skirt")]["failed"])
        finally:
            scene.close()


class TestBody(unittest.TestCase):
    def test_prove_accepts_closed_body_and_rejects_open_or_inverted(self):
        pts, faces = closed_cylinder(0.1, 0.0, 1.0, around=16, rows=6)
        self.assertEqual(B.prove(pts, faces), [])
        self.assertTrue(B.prove(pts, faces[:, ::-1]))  # inverted winding
        self.assertTrue(B.prove(pts, faces[:-1]))      # open edge
        self.assertTrue(H.inside_closed([[0.0, 0.5, 0.0]], pts, faces)[0])
        self.assertFalse(H.inside_closed([[0.2, 0.5, 0.0]], pts, faces)[0])
        sd = B.signed_distance([[0.0, 0.5, 0.0], [0.2, 0.5, 0.0]], pts, faces)
        self.assertLess(sd[0], -0.09)
        self.assertGreater(sd[1], 0.09)


if __name__ == "__main__":
    unittest.main()
