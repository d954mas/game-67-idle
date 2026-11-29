"""The offline host and C11 geometry kernels on synthetic meshes and cylinders.

`--emit <blob>` writes the outfit test_host.c steps through the host and solver directly. With the garment_host library
as argument it tests ramp, stored correctives, bake fixed-point convergence, layered correctives, minimal cache keys,
and C11 garment_geom / MeshBvh invariants.
"""
import json
import os
import sys
import unittest
from pathlib import Path

import numpy as np

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path[:0] = [str(TOOLS), str(Path(__file__).resolve().parent)]
from garment_blob import backstop_to_R, decode, encode  # noqa: E402
from garment import body as B  # noqa: E402
from garment import colliders as Col  # noqa: E402
from garment import cook as CK  # noqa: E402
from garment import corrective as C  # noqa: E402
from garment import host as H  # noqa: E402
from garment import mesh as M  # noqa: E402
from garment import verify as V  # noqa: E402
from garment.body import Body  # noqa: E402
from garment.host import Host, Skeleton, bake, deltas, ramp  # noqa: E402
from garment.outfit import Outfit  # noqa: E402

LIBRARY = None
THICKNESS = 0.004
MATERIAL = dict(density=0.33, stretch=8e-6, bend=450.0, drag=0.4, thickness=THICKNESS, iterations=1, max_edge_strain=0.12,
                aero_drag=0.7, weft_stretch_scale=2.2, diag_stretch_scale=2.8, weft_bend_scale=1.3,
                weft_max_strain=0.18, friction=0.4, compression_limit=0.25)


def sheet_over_cylinder(correctives=(), rate=0.5):
    n = 9
    xs = np.linspace(-0.2, 0.2, n)
    points = np.array([(x, 0.11, z) for z in xs for x in xs])
    faces = np.array([t for j in range(n - 1) for i in range(n - 1)
                      for a, b, c, d in [(j * n + i, j * n + i + 1, (j + 1) * n + i, (j + 1) * n + i + 1)]
                      for t in ((a, c, d), (a, d, b))], dtype=int)
    pin_mask = np.zeros(len(points), bool)
    pin_mask[[j * n + n // 2 for j in range(n)]] = True
    # Permute into canonical [kinematic | free] order required by Blob v6.
    order = np.concatenate([np.flatnonzero(pin_mask), np.flatnonzero(~pin_mask)])
    inv = np.empty_like(order)
    inv[order] = np.arange(len(order))
    points = points[order]
    faces = inv[faces].tolist()
    pins = list(range(int(pin_mask.sum())))
    r = rate * np.abs(points[:, 0])
    toward = -points * [1, 1, 0]
    direction = toward / np.linalg.norm(toward, axis=1, keepdims=True)
    gap = np.maximum(np.linalg.norm(toward, axis=1) - 0.1 - THICKNESS, 0.0)
    backstop = np.where((r > 0)[:, None], np.column_stack([gap, np.full(len(r), 0.1)]), 0.0)
    mesh = CK.cook_mesh("sheet", points, faces, pins, wearable=True, tether_slack=1.12, max_distance=r, backstop=backstop)
    skin = dict(bone=np.zeros((len(points), 4), int), weight=np.tile([1.0, 0, 0, 0], (len(points), 1)))
    piece = dict(id="sheet", mesh=mesh, skin=skin, direction=direction, material=MATERIAL,
                 linear_inertia=0.45, angular_inertia=0.35,
                 correctives=np.concatenate([np.zeros((len(correctives), len(points), 6)),
                                             np.broadcast_to(backstop, (len(correctives), len(points), 2))], 2))
    identity = np.eye(4)[:3].ravel()
    return encode("cylinder", [piece], bones=[("root", identity)],
                  spheres=[(0, (0, 0, -0.3), 0.1), (0, (0, 0, 0.3), 0.1)], cones=[(0, 1)], correctives=correctives)


def cylinder_body(pose):
    angles = np.linspace(0, 2 * np.pi, 33)[:-1]
    zs = np.linspace(-0.4, 0.4, 9)
    ring = np.column_stack([0.1 * np.cos(angles), 0.1 * np.sin(angles)])
    points = np.array([(x, y, z) for z in zs for x, y in ring])
    normals = np.array([(x / 0.1, y / 0.1, 0.0) for z in zs for x, y in ring])
    n = len(angles)
    nv = len(points)
    points = np.vstack([points, [[0.0, 0.0, zs[0]], [0.0, 0.0, zs[-1]]]])
    normals = np.vstack([normals, [[0.0, 0.0, -1.0], [0.0, 0.0, 1.0]]])
    faces = [t for j in range(len(zs) - 1) for i in range(n)
             for a, b, c, d in [(j * n + i, j * n + (i + 1) % n, (j + 1) * n + i, (j + 1) * n + (i + 1) % n)]
             for t in ((a, b, d), (a, d, c))]
    top = (len(zs) - 1) * n
    for i in range(n):
        faces.append((nv, (i + 1) % n, i))
        faces.append((nv + 1, top + i, top + (i + 1) % n))
    m = pose[0]
    return Body(points @ m[:3, :3].T + m[:3, 3], faces, normals @ m[:3, :3].T, np.ones((len(points), 1)), ["root"])


def turned(angle):
    c, s = np.cos(angle), np.sin(angle)
    m = np.eye(4)
    m[:2, :2] = [[c, -s], [s, c]]
    return m[None]


class TestHost(unittest.TestCase):
    def setUp(self):
        self.blob = sheet_over_cylinder()
        self.skeleton = Skeleton(["root"], [-1])

    def test_a_ramp_reaches_the_key_pose(self):
        chain = Skeleton(["a", "b", "c"], [-1, 0, 1])
        bone = np.eye(4)
        bone[1, 3] = 1.0
        rest_locals = [np.eye(4), bone, bone]

        def chained(locals_):
            out = [locals_[0]]
            for local in locals_[1:]:
                out.append(out[-1] @ local)
            return np.stack(out)
        start = chained(rest_locals)
        key = chained([local @ turned(0.4 * (j + 1))[0] for j, local in enumerate(rest_locals)])
        np.testing.assert_allclose(ramp(start, key, 0.0, chain), start, atol=1e-12)
        np.testing.assert_allclose(ramp(start, key, 1.0, chain), key, atol=1e-12)
        half = ramp(start, key, 0.5, chain)
        np.testing.assert_allclose(np.linalg.norm(half[1:, :3, 3] - half[:-1, :3, 3], axis=1), 1.0, atol=1e-12)
        with Host(self.blob, self.skeleton, LIBRARY) as host:
            host.step(turned(0.0), 0.0, reset=True)
            for k in range(30):
                host.step(ramp(turned(0.0), turned(0.6), (k + 1) / 30, self.skeleton), 1 / 30)
            ramped = host.reference(0)
            mt = host.metrics()
            self.assertIn("penetration_m", mt)
            self.assertEqual(mt["finite"], 1.0)
        with Host(self.blob, self.skeleton, LIBRARY) as host:
            host.step(turned(0.6), 0.0, reset=True)
            direct = host.reference(0)
        for a, b in zip(ramped, direct):
            np.testing.assert_allclose(a, b, atol=1e-6)

    def test_a_stored_corrective_is_the_reference_the_solver_sees(self):
        blob = sheet_over_cylinder(["lift"])
        piece = decode(blob)["pieces"][0]
        free = (piece["mesh"]["max_distance"] > 0)[:, None]
        delta = np.where(free, [0.0, 0.05, 0.0], 0.0)
        pose = turned(0.3)
        rest_bs = backstop_to_R(piece["mesh"]["backstop"])
        key_backstop = rest_bs * [2.0, 1.0]
        with Host(blob, self.skeleton, LIBRARY) as host:
            self.assertEqual(host.corrective_count, 1)
            host.set_corrective(0, 0, delta, np.zeros_like(delta), key_backstop)
            host.step(pose, 0.0, reset=True, weights=[1.0])
            x, b = host.reference(0)
            np.testing.assert_allclose(x, (piece["mesh"]["rest"] + delta) @ pose[0, :3, :3].T, atol=1e-6)
            np.testing.assert_allclose(b[free[:, 0]], piece["direction"][free[:, 0]] @ pose[0, :3, :3].T, atol=1e-6)
            np.testing.assert_allclose(host.backstop(0)[free[:, 0]], key_backstop[free[:, 0]], rtol=1e-6, atol=1e-7)
            np.testing.assert_allclose(host.positions(0), x, atol=1e-6)
            host.step(pose, 0.0, reset=True, weights=[0.0])
            np.testing.assert_allclose(host.reference(0)[0], piece["mesh"]["rest"] @ pose[0, :3, :3].T, atol=1e-6)
            np.testing.assert_allclose(host.backstop(0), rest_bs, rtol=1e-6, atol=1e-7)

    def test_a_drape_stored_as_a_corrective_is_the_reference_at_its_key(self):
        blob = sheet_over_cylinder(["drape"])
        decoded = decode(blob)
        key = turned(0.5)
        with Host(blob, self.skeleton, LIBRARY) as host:
            drape = bake(host, turned(0.0), key, fixed=[[0, 1, 0, 0.3]], settle_s=1.0)
            shapes = deltas(decoded, key, self.skeleton, drape, [B.directions(drape[0],
                            decoded["pieces"][0]["mesh"]["faces"], cylinder_body(key))])
            host.set_corrective(0, 0, *shapes[0], backstop_to_R(decoded["pieces"][0]["mesh"]["backstop"]))
            host.step(key, 0.0, reset=True, weights=[1.0])
            np.testing.assert_allclose(host.reference(0)[0], drape[0], atol=1e-5)
            np.testing.assert_allclose(host.positions(0), drape[0], atol=1e-5)

    def test_a_bake_repeats_until_its_drape_is_an_equilibrium(self):
        blob = sheet_over_cylinder(["drape"], rate=0.05)
        key = turned(0.5)
        shapes, record = C.bake(blob, 0, self.skeleton, turned(0.0), key, [], cylinder_body(key), [THICKNESS],
                                floor=[[0, 1, 0, 0.3]], procedure=dict(settle_s=1.0), library=LIBRARY)
        self.assertTrue(record["converged"])
        self.assertGreater(record["passes"], 1)
        self.assertEqual(record["passes"], len(record["drift_by_pass_mm"]))
        self.assertEqual(record["kept_pass"], record["passes"])
        self.assertLessEqual(record["drift_mm"]["sheet"], THICKNESS * 1000)
        rest_d = decode(blob)["pieces"][0]["mesh"]["backstop"][:, 0]
        free = decode(blob)["pieces"][0]["mesh"]["max_distance"] > 0
        self.assertLess(float(shapes[0][2][free, 0].mean()), float(rest_d[free].mean()))
        with Host(blob, self.skeleton, LIBRARY) as host:
            host.set_corrective(0, 0, *shapes[0])
            host.step(key, 0.0, reset=True, convexes=[[[0, 1, 0, 0.3]]], weights=[1.0])
            np.testing.assert_allclose(host.backstop(0)[free], shapes[0][2][free], rtol=1e-6, atol=1e-7)
            for _ in range(120):
                host.step(key, 1 / 30, convexes=[[[0, 1, 0, 0.3]]], weights=[1.0])
            gap = np.linalg.norm(host.positions(0) - host.reference(0)[0], axis=1)
            self.assertLessEqual(float(np.percentile(gap, 99)), THICKNESS)
        _, once = C.bake(blob, 0, self.skeleton, turned(0.0), key, [], cylinder_body(key), [THICKNESS],
                         floor=[[0, 1, 0, 0.3]], procedure=dict(settle_s=1.0), library=LIBRARY, max_passes=1)
        self.assertFalse(once["converged"])
        self.assertEqual((once["passes"], once["kept_pass"]), (1, 1))
        self.assertGreater(once["drift_mm"]["sheet"], THICKNESS * 1000)

    def test_a_bake_keeps_its_best_pass(self):
        self.assertEqual(C.best_pass([3.0, 1.5, 2.0]), 1)
        self.assertEqual(C.best_pass([2.0, 1.0, 1.0]), 1)
        self.assertEqual(C.best_pass([0.5]), 0)

    def test_the_inverse_recovers_split_weights_under_rotation(self):
        n = 9
        rng = np.random.default_rng(7)
        points = np.c_[rng.uniform(-0.2, 0.2, (n, 2)), rng.uniform(-0.05, 0.05, n)]
        direction = rng.normal(size=(n, 3))
        direction /= np.linalg.norm(direction, axis=1, keepdims=True)
        split = rng.uniform(0.2, 0.8, n)
        bone = np.zeros((n, 4), int)
        bone[:, 1] = 1
        weight = np.zeros((n, 4))
        weight[:, 0], weight[:, 1] = split, 1 - split
        decoded = dict(bones=[("a", np.eye(4)[:3].ravel()), ("b", np.eye(4)[:3].ravel())],
                       pieces=[dict(skin=dict(bone=bone, weight=weight), direction=direction,
                                    mesh=dict(rest=points, max_distance=np.full(n, 0.1)))])
        skeleton = Skeleton(["a", "b"], [-1, 0])
        c, s = np.cos(0.6), np.sin(0.6)
        pose = np.tile(np.eye(4), (2, 1, 1))
        pose[0, :3, :3] = [[c, -s, 0], [s, c, 0], [0, 0, 1]]
        pose[1, :3, :3] = [[1, 0, 0], [0, np.cos(-1.1), -np.sin(-1.1)], [0, np.sin(-1.1), np.cos(-1.1)]]
        pose[1, :3, 3] = [0.05, 0.3, -0.1]
        delta = rng.uniform(-0.03, 0.03, (n, 3))
        turn = rng.normal(size=(n, 3)) * 0.3 + direction
        turn = turn / np.linalg.norm(turn, axis=1, keepdims=True) - direction
        m = np.einsum("v,ij->vij", split, pose[0]) + np.einsum("v,ij->vij", 1 - split, pose[1])
        settled = np.einsum("vij,vj->vi", m[:, :3, :3], points + delta) + m[:, :3, 3]
        dirs = np.einsum("vij,vj->vi", m[:, :3, :3], direction + turn)
        dirs /= np.linalg.norm(dirs, axis=1, keepdims=True)
        (got_delta, got_turn), = deltas(decoded, pose, skeleton, [settled], [dirs])
        np.testing.assert_allclose(got_delta, delta, atol=1e-9)
        np.testing.assert_allclose(got_turn, turn, atol=1e-9)

    def test_an_outfit_bakes_a_corrective_and_caches_by_minimal_key(self):
        import test_authoring as A
        scene = A.Scene()
        try:
            (scene.root / "colliders.json").write_text(json.dumps(dict(
                schema="garment.colliders.v1", body_sha256="", cones=[[0, 1]],
                spheres=[dict(name="a", bone="root", center=[0, 0, 0], radius=0.1),
                         dict(name="b", bone="root", center=[0, 1, 0], radius=0.1)])), encoding="utf-8")
            o = scene.outfit(colliders="colliders.json")
            p = A.skirt(o)
            key = np.tile(np.eye(4), (3, 1, 1))
            key[1, 2, 3] = 0.06
            previous = os.environ.get("GARMENT_HOST")
            if LIBRARY:
                os.environ["GARMENT_HOST"] = str(LIBRARY)
            try:
                o.corrective("lean", pose=key, convexes=[])
                p.paint("r", p.f.all & ~p.pins, 0.05)
                data = CK.read_sidecar(o.write().read_bytes())
            finally:
                if LIBRARY:
                    os.environ.pop("GARMENT_HOST") if previous is None else os.environ.__setitem__("GARMENT_HOST", previous)
            record, = data.correctives
            self.assertTrue(record["converged"])
            self.assertEqual(data.corrective_names, ["lean"])
            self.assertTrue(np.all(data.piece("skirt").r[data.piece("skirt").r > 0] == np.float32(0.05)))
            delta, _, _ = data.piece("skirt").correctives["lean"]
            self.assertTrue(np.all(delta[data.piece("skirt").r == 0] == 0))
            self.assertGreater(float(np.abs(delta).max()), 0.01)
            # Second build with matching minimal key reuses cached deltas without loading garment_host.
            os.environ["GARMENT_HOST"] = str(scene.root / "no-such-host.dll")
            try:
                again = scene.outfit(colliders="colliders.json")
                q = A.skirt(again)
                q.paint("r", q.f.all & ~q.pins, 0.05)
                again.corrective("lean", pose=key, convexes=[])
                self.assertEqual(CK.write_sidecar(again.built()), CK.write_sidecar(data))
                q.paint("r", q.f.all & ~q.pins, 0.06)
                with self.assertRaises((OSError, ValueError, FileNotFoundError)):
                    again.built()
            finally:
                os.environ.pop("GARMENT_HOST") if previous is None else os.environ.__setitem__("GARMENT_HOST", previous)
            if LIBRARY:
                os.environ["GARMENT_HOST"] = str(LIBRARY)
            try:
                os.environ["GARMENT_REBAKE"] = "1"
                once = scene.outfit(colliders="colliders.json")
                A.skirt(once)
                once.corrective("lean", pose=key, convexes=[], max_passes=1)
                with self.assertRaisesRegex(ValueError, "did not converge"):
                    once.built()
            finally:
                os.environ.pop("GARMENT_REBAKE")
                if LIBRARY:
                    os.environ.pop("GARMENT_HOST") if previous is None else os.environ.__setitem__("GARMENT_HOST", previous)
        finally:
            scene.close()

    def test_a_layered_corrective_keeps_the_layer_order_at_its_key(self):
        import test_authoring as A
        scene = A.Scene()
        previous = os.environ.get("GARMENT_HOST")
        try:
            (scene.root / "colliders.json").write_text(json.dumps(A.COLLIDERS), encoding="utf-8")
            if LIBRARY:
                os.environ["GARMENT_HOST"] = str(LIBRARY)
            o = scene.outfit(colliders="colliders.json")
            inner = A.skirt(o)
            outer = o.piece("over", 2, "plain")
            x, f = A.tube(0.0, 0.16, 0.55, 0.88, around=24, rows=8)
            outer.set_mesh(x, f)
            outer.pin(outer.f.y > 0.879)
            outer.weights_transfer(M.Surface(inner.x, inner.faces, inner.w, inner.joints))
            outer.gradient(rate=0.5, cap=0.2)
            o.layer("over", "skirt")
            key = np.tile(np.eye(4), (3, 1, 1))
            key[1, 2, 3] = 0.06
            o.corrective("lean", pose=key, convexes=[])
            data = CK.write_sidecar(o.built())
            record, = CK.read_sidecar(data).correctives
            self.assertTrue(record["converged"])
            spec, = V.corrective_specs(CK.read_sidecar(data), [])
            g8 = V.clip_gates(A.verify_data(o, data), spec, ("G8",))[("G8", "over>skirt", "lean")]
            self.assertGreater(g8["samples"], 0)
            self.assertFalse(g8["failed"], g8["worst"])
            self.assertEqual(record["layers"]["over>skirt"]["short"], 0)
        finally:
            os.environ.pop("GARMENT_HOST", None) if previous is None else os.environ.__setitem__("GARMENT_HOST", previous)
            scene.close()

    def test_a_drape_whose_outer_layer_sank_into_the_inner_is_moved_out(self):
        import test_authoring as A
        scene = A.Scene()
        try:
            o = scene.outfit()
            inner = A.skirt(o)
            outer = o.piece("over", 2, "plain")
            x, f = A.tube(0.0, 0.16, 0.55, 0.88, around=24, rows=8)
            outer.set_mesh(x, f)
            outer.pin(outer.f.y > 0.879)
            outer.weights_transfer(M.Surface(inner.x, inner.faces, inner.w, inner.joints))
            outer.gradient(rate=0.5, cap=0.2)
            o.layer("over", "skirt")
            built = o.built()
            blob = CK.cook_blob("synthetic", built, o.model, o.fabrics, dict(spheres=[], cones=[]), (0.0, 0.0))[0]
            decoded = decode(blob)
            glb = o.model.glb
            skeleton = Skeleton.from_glb(glb)
            key = H.rest_pose(glb, skeleton)
            frames = M.skin_matrices(glb, built.joint_names, built.inverse_bind_matrices(), M.rest_worlds(glb))
            coat = built.piece("over")
            sunk = coat.points.astype(float).copy()
            free = (coat.r > 0) & (coat.points[:, 1] < 0.8)
            radial = sunk * [1, 0, 1]
            sunk[free] -= 0.025 * radial[free] / np.linalg.norm(radial[free], axis=1, keepdims=True)
            drape = [built.piece("skirt").points.astype(float), sunk]
            maps = C.body_rule(decoded, o.body, [A.FABRIC["thickness"]] * 2)

            def gated(shapes):
                for p, shape in zip(built.pieces, shapes):
                    p.correctives["sit"] = tuple(np.asarray(a, np.float32) for a in shape)
                built.correctives = [dict(name="sit", pose=dict(joints=A.JOINTS, matrices=np.tile(np.eye(4), (3, 1, 1)).tolist()))]
                data = CK.write_sidecar(built)
                spec, = V.corrective_specs(CK.read_sidecar(data), [])
                return V.clip_gates(A.verify_data(o, data), spec, ("G8",))[("G8", "over>skirt", "sit")]

            plain, record = C.drape_shapes(decoded, key, skeleton, drape, maps)
            self.assertEqual(record, {})
            self.assertTrue(gated(plain)["failed"])
            room = C.LayerRoom(built, o.layer_rules, o.body, [A.FABRIC["thickness"]] * 2, frames)
            layered, record = C.drape_shapes(decoded, key, skeleton, drape, maps, room)
            self.assertGreater(record["over>skirt"]["moved"], 0)
            self.assertEqual(record["over>skirt"]["short"], 0)
            self.assertGreater(record["over>skirt"]["moved_mm"], 10.0)
            result = gated(layered)
            self.assertGreater(result["samples"], 0)
            self.assertFalse(result["failed"], result["worst"])
        finally:
            scene.close()

    def test_a_pinned_outer_vertex_clears_g8_by_moving_free_inner_inward(self):
        import test_authoring as A
        scene = A.Scene()
        try:
            o = scene.outfit()
            inner = A.skirt(o)
            outer = o.piece("over", 2, "plain")
            x, f = A.tube(0.0, 0.16, 0.55, 0.85, around=24, rows=8)
            outer.set_mesh(x, f)
            outer.pin(outer.f.y > 0.78)
            outer.weights_transfer(M.Surface(inner.x, inner.faces, inner.w, inner.joints))
            outer.gradient(rate=0.5, cap=0.2)
            o.layer("over", "skirt")
            built = o.built()
            blob = CK.cook_blob("synthetic", built, o.model, o.fabrics, dict(spheres=[], cones=[]), (0.0, 0.0))[0]
            decoded = decode(blob)
            glb = o.model.glb
            skeleton = Skeleton.from_glb(glb)
            key = H.rest_pose(glb, skeleton)
            frames = M.skin_matrices(glb, built.joint_names, built.inverse_bind_matrices(), M.rest_worlds(glb))
            skirt_p = built.piece("skirt")
            coat = built.piece("over")
            swollen = skirt_p.points.astype(float).copy()
            free_in = (skirt_p.r > 0) & (skirt_p.points[:, 1] > 0.74) & (skirt_p.points[:, 1] < 0.86)
            radial = swollen * [1, 0, 1]
            swollen[free_in] += 0.025 * radial[free_in] / np.linalg.norm(radial[free_in], axis=1, keepdims=True)
            drape = [swollen, coat.points.astype(float)]
            maps = C.body_rule(decoded, o.body, [A.FABRIC["thickness"]] * 2)

            def gated(shapes):
                for p, shape in zip(built.pieces, shapes):
                    p.correctives["sit"] = tuple(np.asarray(a, np.float32) for a in shape)
                built.correctives = [dict(name="sit", pose=dict(joints=A.JOINTS, matrices=np.tile(np.eye(4), (3, 1, 1)).tolist()))]
                data = CK.write_sidecar(built)
                spec, = V.corrective_specs(CK.read_sidecar(data), [])
                return V.clip_gates(A.verify_data(o, data), spec, ("G8",))[("G8", "over>skirt", "sit")]

            plain, _ = C.drape_shapes(decoded, key, skeleton, drape, maps)
            self.assertTrue(gated(plain)["failed"])
            room = C.LayerRoom(built, o.layer_rules, o.body, [A.FABRIC["thickness"]] * 2, frames)
            layered, record = C.drape_shapes(decoded, key, skeleton, drape, maps, room)
            self.assertEqual(record["over>skirt"]["short"], 0)
            self.assertTrue(np.allclose(layered[1][0][coat.r == 0], 0.0))
            self.assertFalse(gated(layered)["failed"])
        finally:
            scene.close()

    def test_a_skeleton_without_the_blob_joints_is_refused(self):
        with self.assertRaisesRegex(ValueError, "missing joints"):
            Host(self.blob, Skeleton(["other"], [-1]), LIBRARY)

    def test_c_geom_kernels_and_persistent_bvh(self):
        import test_authoring as A
        verts, faces = A.closed_cylinder(0.12, 0.0, 1.0, around=24, rows=12)
        ov_v = np.vstack([verts, verts + np.array([0.10, 0.0, 0.0])])
        ov_f = np.vstack([faces, faces + len(verts)])
        rng = np.random.default_rng(7)
        pts = rng.uniform([-0.25, -0.1, -0.25], [0.25, 1.1, 0.25], (80, 3))
        r = np.where(rng.random(len(pts)) < 0.2, 0.0, rng.uniform(0.002, 0.08, len(pts)))
        # Persistent MeshBvh matches one-shot kernels bit-for-bit.
        with H.MeshBvh(verts, faces) as bvh:
            np.testing.assert_array_equal(bvh.inside_closed(pts), H.inside_closed(pts, verts, faces))
            np.testing.assert_array_equal(bvh.body_penetration(pts, 0.002), H.body_penetration(pts, verts, faces, 0.002))
            np.testing.assert_array_equal(bvh.reach_violation(pts, r, 0.006), H.reach_violation(pts, verts, faces, r, 0.006))
            f1, b1, d1 = bvh.closest_surface(pts)
            f2, b2, d2 = H.closest_surface(pts, verts, faces)
            np.testing.assert_array_equal(f1, f2)
            np.testing.assert_array_equal(b1, b2)
            np.testing.assert_array_equal(d1, d2)
        # Overlapping closed parts (winding == 2 in overlap): ray-winding treats overlap as inside.
        ov_pts = np.array([[0.05, 0.5, 0.0], [0.0, 0.5, 0.0], [0.10, 0.5, 0.0], [-0.2, 0.5, 0.0]])
        np.testing.assert_array_equal(H.inside_closed(ov_pts, ov_v, ov_f), [True, True, True, False])
        # Edge cases: empty inputs, OOB face index, degenerate triangles.
        self.assertEqual(len(H.winding(np.zeros((0, 3)), verts[faces])), 0)
        self.assertEqual(len(H.inside_closed(np.zeros((0, 3)), verts, faces)), 0)
        self.assertEqual(len(H.reach_violation(np.zeros((0, 3)), verts, faces, np.zeros(0), 0.006)), 0)
        np.testing.assert_array_equal(H.reach_violation(pts[:4], verts, np.zeros((0, 3), int), r[:4], 0.006), np.zeros(4))
        with self.assertRaises(RuntimeError):
            H.closest_surface(pts[:2], verts[:2], np.array([[0, 1, 5]], int))
        self.assertIsNotNone(H.give_way(np.zeros(0), np.zeros(0), np.zeros(0), np.zeros(0), np.zeros(0),
                                        np.zeros(0), 0.5, 0.1, 0.1, Col.CUTS, 4))
        deg_v = np.array([[0.0, 0.0, 0.0], [0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, 0.0, 0.0]], float)
        deg_f = np.array([[0, 1, 2], [0, 3, 2]], int)
        deg_q = np.array([[0.25, 0.5, 0.0], [2.0, 0.0, 0.0], [-1.0, 0.0, 0.0]], float)
        _, deg_b, deg_d = H.closest_surface(deg_q, deg_v, deg_f)
        self.assertTrue(np.all(np.isfinite(deg_b)) and np.all(np.isfinite(deg_d)))
        np.testing.assert_allclose(deg_d, [0.5, 1.0, 1.0], atol=1e-12)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--emit"]:
        Path(sys.argv[2]).write_bytes(sheet_over_cylinder())
    else:
        LIBRARY = sys.argv.pop(1) if len(sys.argv) > 1 else None
        unittest.main()
