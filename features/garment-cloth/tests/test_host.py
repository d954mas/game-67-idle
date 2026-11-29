"""The offline host on a synthetic sheet over a cylinder.

`--emit <blob>` writes the outfit test_host.c steps through the host and through the solver directly. With the
garment_host library as the argument it runs the Python side: a ramp reaches its key pose, a stored corrective is the
reference the solver sees, and a bake converges to a drape that is an equilibrium of the runtime."""
import os
import sys
import unittest
from pathlib import Path

import numpy as np

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path[:0] = [str(TOOLS), str(Path(__file__).resolve().parent)]
from garment_blob import decode, encode  # noqa: E402
from garment.cook import cook_mesh  # noqa: E402
from garment import corrective as C  # noqa: E402
from garment.body import Body  # noqa: E402
from garment.host import Host, Skeleton, bake, deltas, ramp  # noqa: E402
from garment.outfit import Outfit  # noqa: E402

LIBRARY = None
THICKNESS = 0.004
MATERIAL = dict(density=0.33, stretch=8e-6, bend=450.0, drag=0.4, thickness=THICKNESS, iterations=1, max_edge_strain=0.12,
                aero_drag=0.7, weft_stretch_scale=2.2, diag_stretch_scale=2.8, weft_bend_scale=1.3,
                weft_max_strain=0.18, friction=0.4, compression_limit=0.25)


def sheet_over_cylinder(correctives=(), rate=0.5):
    """A 0.4 m sheet 6 mm above a cylinder of radius 0.1 along Z, pinned along the cylinder's top line, on one joint,
    free to leave its reference by rate x its distance from the pins; with corrective names, each a shape that changes
    nothing (zero deltas, the rest backstop at the key) to store a bake in."""
    n = 9
    xs = np.linspace(-0.2, 0.2, n)
    points = np.array([(x, 0.11, z) for z in xs for x in xs])
    faces = [t for j in range(n - 1) for i in range(n - 1)
             for a, b, c, d in [(j * n + i, j * n + i + 1, (j + 1) * n + i, (j + 1) * n + i + 1)]
             for t in ((a, c, d), (a, d, b))]
    pins = [j * n + n // 2 for j in range(n)]
    r = rate * np.abs(points[:, 0])
    toward = -points * [1, 1, 0]
    direction = toward / np.linalg.norm(toward, axis=1, keepdims=True)
    # The backstop is the cylinder: d is the gap to its surface, R its radius.
    gap = np.maximum(np.linalg.norm(toward, axis=1) - 0.1 - THICKNESS, 0.0)
    backstop = np.where((r > 0)[:, None], np.column_stack([gap, np.full(len(r), 0.1)]), 0.0)
    mesh = cook_mesh("sheet", points, faces, pins, wearable=True, tether_slack=1.12, max_distance=r, backstop=backstop)
    skin = dict(bone=np.zeros((len(points), 4), int), weight=np.tile([1.0, 0, 0, 0], (len(points), 1)))
    piece = dict(id="sheet", mesh=mesh, skin=skin, direction=direction, material=MATERIAL, render_vertices=len(points),
                 linear_inertia=0.45, angular_inertia=0.35,
                 correctives=np.concatenate([np.zeros((len(correctives), len(points), 6)),
                                             np.broadcast_to(backstop, (len(correctives), len(points), 2))], 2))
    identity = np.eye(4)[:3].ravel()
    return encode("cylinder", [piece], bones=[("root", identity)],
                  spheres=[(0, (0, 0, -0.3), 0.1), (0, (0, 0, 0.3), 0.1)], cones=[(0, 1)], correctives=correctives)


def cylinder_body(pose):
    """The cylinder as a closed body surface on the one joint, posed: what the body direction rule reads."""
    angles = np.linspace(0, 2 * np.pi, 33)[:-1]
    zs = np.linspace(-0.4, 0.4, 9)
    ring = np.column_stack([0.1 * np.cos(angles), 0.1 * np.sin(angles)])
    points = np.array([(x, y, z) for z in zs for x, y in ring])
    normals = np.array([(x / 0.1, y / 0.1, 0.0) for z in zs for x, y in ring])
    n = len(angles)
    faces = [t for j in range(len(zs) - 1) for i in range(n)
             for a, b, c, d in [(j * n + i, j * n + (i + 1) % n, (j + 1) * n + i, (j + 1) * n + (i + 1) % n)]
             for t in ((a, b, d), (a, d, c))]
    m = pose[0]
    return Body(points @ m[:3, :3].T + m[:3, 3], faces, normals @ m[:3, :3].T, np.ones((len(points), 1)), ["root"],
                complete=True)


def turned(angle):
    """A one-joint pose turned about +Z, (1, 4, 4)."""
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
        # Between them each bone keeps its length: the joints turn, they do not cut the chord.
        half = ramp(start, key, 0.5, chain)
        np.testing.assert_allclose(np.linalg.norm(half[1:, :3, 3] - half[:-1, :3, 3], axis=1), 1.0, atol=1e-12)
        # Stepped along the ramp, the host's reference ends on the key pose's reference.
        with Host(self.blob, self.skeleton, LIBRARY) as host:
            host.step(turned(0.0), 0.0, reset=True)
            for k in range(30):
                host.step(ramp(turned(0.0), turned(0.6), (k + 1) / 30, self.skeleton), 1 / 30)
            ramped = host.reference(0)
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
        key_backstop = np.asarray(piece["mesh"]["backstop"], float) * [2.0, 1.0]
        with Host(blob, self.skeleton, LIBRARY) as host:
            self.assertEqual(host.corrective_count, 1)
            host.set_corrective(0, 0, delta, np.zeros_like(delta), key_backstop)
            host.step(pose, 0.0, reset=True, weights=[1.0])
            x, b = host.reference(0)
            np.testing.assert_allclose(x, (piece["mesh"]["rest"] + delta) @ pose[0, :3, :3].T, atol=1e-6)
            np.testing.assert_allclose(b, piece["direction"] @ pose[0, :3, :3].T, atol=1e-6)
            # At weight 1 the solver holds the key's backstop, as stored.
            np.testing.assert_array_equal(host.backstop(0), key_backstop.astype(np.float32))
            # Lifted clear of the cylinder, the reset puts the cloth on that reference.
            np.testing.assert_allclose(host.positions(0), x, atol=1e-6)
            host.step(pose, 0.0, reset=True, weights=[0.0])
            np.testing.assert_allclose(host.reference(0)[0], piece["mesh"]["rest"] @ pose[0, :3, :3].T, atol=1e-6)
            np.testing.assert_array_equal(host.backstop(0), piece["mesh"]["backstop"])

    def test_a_drape_stored_as_a_corrective_is_the_reference_at_its_key(self):
        blob = sheet_over_cylinder(["drape"])
        decoded = decode(blob)
        key = turned(0.5)
        with Host(blob, self.skeleton, LIBRARY) as host:
            drape = bake(host, turned(0.0), key, fixed=[[0, 1, 0, 0.3]], settle_s=1.0)
            shapes = deltas(decoded, key, self.skeleton, drape, [C.body_maps.directions(drape[0],
                            decoded["pieces"][0]["mesh"]["faces"], cylinder_body(key))])
            host.set_corrective(0, 0, *shapes[0], decoded["pieces"][0]["mesh"]["backstop"])
            host.step(key, 0.0, reset=True, weights=[1.0])
            np.testing.assert_allclose(host.reference(0)[0], drape[0], atol=1e-5)
            np.testing.assert_allclose(host.positions(0), drape[0], atol=1e-5)

    def test_a_bake_repeats_until_its_drape_is_an_equilibrium(self):
        # A small max distance holds the first drape short of where the fabric hangs: each pass moves the reference
        # onto the drape and the cloth falls further, so the bake needs more than one pass.
        blob = sheet_over_cylinder(["drape"], rate=0.05)
        key = turned(0.5)
        shapes, record = C.bake(blob, 0, self.skeleton, turned(0.0), key, [], cylinder_body(key), [THICKNESS],
                                floor=[[0, 1, 0, 0.3]], procedure=dict(settle_s=1.0), library=LIBRARY)
        self.assertTrue(record["converged"])
        self.assertGreater(record["passes"], 1)
        self.assertEqual(record["passes"], len(record["drift_by_pass_mm"]))
        self.assertEqual(record["kept_pass"], record["passes"])
        self.assertLessEqual(record["drift_mm"]["sheet"], THICKNESS * 1000)
        # The key backstop is measured on the drape: the sheet hangs closer to the cylinder than at rest.
        rest_d = decode(blob)["pieces"][0]["mesh"]["backstop"][:, 0]
        free = decode(blob)["pieces"][0]["mesh"]["max_distance"] > 0
        self.assertLess(float(shapes[0][2][free, 0].mean()), float(rest_d[free].mean()))
        # An independent hold, twice as long as the bake's: reset onto the stored corrective, the cloth stays within
        # the fabric's thickness of it, on the stored backstop.
        with Host(blob, self.skeleton, LIBRARY) as host:
            host.set_corrective(0, 0, *shapes[0])
            host.step(key, 0.0, reset=True, convexes=[[[0, 1, 0, 0.3]]], weights=[1.0])
            np.testing.assert_array_equal(host.backstop(0), shapes[0][2].astype(np.float32))
            for _ in range(120):
                host.step(key, 1 / 30, convexes=[[[0, 1, 0, 0.3]]], weights=[1.0])
            gap = np.linalg.norm(host.positions(0) - host.reference(0)[0], axis=1)
            self.assertLessEqual(float(np.percentile(gap, 99)), THICKNESS)
        # The same bake with one pass does not converge, and says so: the outfit refuses such a record.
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
        # Two joints turned differently and vertices split over them: the blended linear part is not a rotation, and
        # the inverse must still give back the rest-space deltas a drape was made of.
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

    def test_an_outfit_bakes_a_corrective_into_its_sidecar(self):
        import json
        import test_authoring as A
        from garment import sidecar as sc
        scene = A.Scene(A.cylinder_scene())
        try:
            (scene.root / "colliders.json").write_text(json.dumps(dict(
                schema="garment.colliders.v1", body_sha256="", cones=[[0, 1]],
                spheres=[dict(name="a", bone="root", center=[0, 0, 0], radius=0.1),
                         dict(name="b", bone="root", center=[0, 1, 0], radius=0.1)])), encoding="utf-8")
            o = Outfit(None, scene.root, "model.glb", body=["skin"], fabrics={"plain": A.FABRIC}, colliders="colliders.json")
            p = A.skirt(o)
            key = np.tile(np.eye(4), (3, 1, 1))
            key[1, 2, 3] = 0.06  # the joint the skirt's lower half follows steps forward into the body's side
            # The outfit bakes through the library GARMENT_HOST names, the one under test here.
            previous = os.environ.get("GARMENT_HOST")
            if LIBRARY:
                os.environ["GARMENT_HOST"] = str(LIBRARY)
            try:
                o.corrective("lean", pose=key, convexes=[])
                # Declared before the last edit: the build bakes on the final state, whatever the order.
                p.paint("r", p.f.all & ~p.pins, 0.05)
                data = sc.read(o.write().read_bytes())
            finally:
                if LIBRARY:
                    os.environ.pop("GARMENT_HOST") if previous is None else os.environ.__setitem__("GARMENT_HOST", previous)
            record, = data.correctives
            self.assertTrue(record["converged"])
            self.assertIn("colliders.json", o.inputs)
            self.assertEqual(data.corrective_names, ["lean"])
            self.assertTrue(np.all(data.piece("skirt").r[data.piece("skirt").r > 0] == np.float32(0.05)))
            delta, _, _ = data.piece("skirt").correctives["lean"]
            self.assertTrue(np.all(delta[data.piece("skirt").r == 0] == 0))
            self.assertGreater(float(np.abs(delta).max()), 0.01)
            from garment.cook import stale
            self.assertEqual([s for s in stale(data, scene.root, Path(__file__)) if s.startswith("corrective")], [])
            # A solver change makes every baked corrective stale, and stale() says so.
            moved = sc.read(sc.write(data))
            moved.correctives[0]["key"]["runtime_sha256"] = "0" * 64
            self.assertIn("corrective lean: the runtime sources changed since its bake",
                          stale(moved, scene.root, Path(__file__)))
            # Its recorded inputs all match: a second build keeps the committed deltas and needs no host at all.
            os.environ["GARMENT_HOST"] = str(scene.root / "no-such-host.dll")
            try:
                again = Outfit(None, scene.root, "model.glb", body=["skin"], fabrics={"plain": A.FABRIC},
                               colliders="colliders.json")
                q = A.skirt(again)
                q.paint("r", q.f.all & ~q.pins, 0.05)
                again.corrective("lean", pose=key, convexes=[])
                self.assertEqual(sc.write(again.built()), sc.write(data))
                # A changed input makes it stale: the build would bake again (here it cannot: no host).
                q.paint("r", q.f.all & ~q.pins, 0.06)
                with self.assertRaises((OSError, ValueError, FileNotFoundError)):
                    again.built()
            finally:
                os.environ.pop("GARMENT_HOST") if previous is None else os.environ.__setitem__("GARMENT_HOST", previous)
            # A bake that cannot converge in its passes stops the build.
            if LIBRARY:
                os.environ["GARMENT_HOST"] = str(LIBRARY)
            try:
                os.environ["GARMENT_REBAKE"] = "1"
                once = Outfit(None, scene.root, "model.glb", body=["skin"], fabrics={"plain": A.FABRIC},
                              colliders="colliders.json")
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
        # A coat over the skirt, both on the joint that steps forward into the body's side at the key: the bake drapes
        # each piece against the body alone (no cloth-to-cloth contact), so both end on the body and the coat in the
        # skirt unless the bake gives the corrected configuration the room the layer rule needs.
        import json
        import test_authoring as A
        from garment import gates
        from garment import sidecar as sc
        from garment.model import Surface
        scene = A.Scene(A.cylinder_scene())
        previous = os.environ.get("GARMENT_HOST")
        try:
            (scene.root / "colliders.json").write_text(json.dumps(A.COLLIDERS), encoding="utf-8")
            if LIBRARY:
                os.environ["GARMENT_HOST"] = str(LIBRARY)
            o = Outfit(None, scene.root, "model.glb", body=["skin"], fabrics={"plain": A.FABRIC}, colliders="colliders.json")
            inner = A.skirt(o)
            outer = o.piece("over", 2, "plain")
            x, f = A.tube(0.0, 0.16, 0.55, 0.88, around=24, rows=8)
            outer.set_mesh(x, f)
            outer.pin(outer.f.y > 0.879)
            outer.weights_transfer(Surface(inner.x, inner.faces, inner.w, inner.joints))
            outer.gradient(rate=0.5, cap=0.2)
            o.layer("over", "skirt")
            key = np.tile(np.eye(4), (3, 1, 1))
            key[1, 2, 3] = 0.06
            o.corrective("lean", pose=key, convexes=[])
            data = sc.write(o.built())
            record, = sc.read(data).correctives
            self.assertTrue(record["converged"])
            spec, = gates.corrective_specs(sc.read(data), [])
            g8 = gates.clip_gates(A.gate_data(o, data), spec, ("G8",))[("G8", "over>skirt", "lean")]
            self.assertGreater(g8["samples"], 0)
            self.assertFalse(g8["failed"], g8["worst"])
            self.assertEqual(record["layers"]["over>skirt"]["short"], 0)
        finally:
            os.environ.pop("GARMENT_HOST", None) if previous is None else os.environ.__setitem__("GARMENT_HOST", previous)
            scene.close()

    def test_a_drape_whose_outer_layer_sank_into_the_inner_is_moved_out_by_the_room_the_layer_rule_needs(self):
        # A coat drape pushed 25 mm into the skirt over its free lower part (gravity on a lap does this: the bake has no
        # cloth-to-cloth contact): as drawn, the layer gate fails at the key; with the layer room the coat moves out
        # until every gap leaves the skirt its max distance and both fabrics, and its key distance is the room left.
        import test_authoring as A
        from garment import gates
        from garment import model as Mo
        from garment import sidecar as sc
        from garment.model import Surface
        scene = A.Scene(A.cylinder_scene())
        try:
            o = Outfit(None, scene.root, "model.glb", body=["skin"], fabrics={"plain": A.FABRIC})
            inner = A.skirt(o)
            outer = o.piece("over", 2, "plain")
            x, f = A.tube(0.0, 0.16, 0.55, 0.88, around=24, rows=8)
            outer.set_mesh(x, f)
            outer.pin(outer.f.y > 0.879)
            outer.weights_transfer(Surface(inner.x, inner.faces, inner.w, inner.joints))
            outer.gradient(rate=0.5, cap=0.2)
            o.layer("over", "skirt")
            built = o.built()
            colliders = dict(spheres=[], cones=[])
            from garment import cook
            blob = cook.cook_blob("synthetic", built, o.model, o.fabrics, colliders, (0.0, 0.0))[0]
            decoded = decode(blob)
            glb = o.model.glb
            skeleton = Skeleton.from_glb(glb)
            key = C.H.rest_pose(glb, skeleton)
            frames = Mo.skin_matrices(glb, built.joint_names, built.inverse_bind_matrices(), Mo.rest_worlds(glb))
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
                data = sc.write(built)
                spec, = gates.corrective_specs(sc.read(data), [])
                return gates.clip_gates(A.gate_data(o, data), spec, ("G8",))[("G8", "over>skirt", "sit")]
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

    def test_a_pinned_outer_vertex_over_a_free_inner_triangle_clears_g8_by_moving_the_inner_inward(self):
        # When an outer vertex is pinned (r == 0) over a free inner triangle whose drape rose into the layer margin,
        # the outer pin stays fixed and LayerRoom moves only the free inner corners inward so G8 holds.
        import test_authoring as A
        from garment import cook, gates
        from garment import model as Mo
        from garment import sidecar as sc
        from garment.model import Surface
        scene = A.Scene(A.cylinder_scene())
        try:
            o = Outfit(None, scene.root, "model.glb", body=["skin"], fabrics={"plain": A.FABRIC})
            inner = A.skirt(o)
            outer = o.piece("over", 2, "plain")
            x, f = A.tube(0.0, 0.16, 0.55, 0.85, around=24, rows=8)
            outer.set_mesh(x, f)
            outer.pin(outer.f.y > 0.78)
            outer.weights_transfer(Surface(inner.x, inner.faces, inner.w, inner.joints))
            outer.gradient(rate=0.5, cap=0.2)
            o.layer("over", "skirt")
            built = o.built()
            blob = cook.cook_blob("synthetic", built, o.model, o.fabrics, dict(spheres=[], cones=[]), (0.0, 0.0))[0]
            decoded = decode(blob)
            glb = o.model.glb
            skeleton = Skeleton.from_glb(glb)
            key = C.H.rest_pose(glb, skeleton)
            frames = Mo.skin_matrices(glb, built.joint_names, built.inverse_bind_matrices(), Mo.rest_worlds(glb))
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
                data = sc.write(built)
                spec, = gates.corrective_specs(sc.read(data), [])
                return gates.clip_gates(A.gate_data(o, data), spec, ("G8",))[("G8", "over>skirt", "sit")]

            plain, _ = C.drape_shapes(decoded, key, skeleton, drape, maps)
            self.assertTrue(gated(plain)["failed"])
            room = C.LayerRoom(built, o.layer_rules, o.body, [A.FABRIC["thickness"]] * 2, frames)
            layered, record = C.drape_shapes(decoded, key, skeleton, drape, maps, room)
            self.assertEqual(record["over>skirt"]["short"], 0)
            # Pinned outer vertices keep zero delta while G8 passes.
            self.assertTrue(np.allclose(layered[1][0][coat.r == 0], 0.0))
            result = gated(layered)
            self.assertFalse(result["failed"], result["worst"])
        finally:
            scene.close()

    def test_a_skeleton_without_the_blob_joints_is_refused(self):
        with self.assertRaisesRegex(ValueError, "missing joints"):
            Host(self.blob, Skeleton(["other"], [-1]), LIBRARY)


class _Stamp:
    def __init__(self, value):
        self.value = value

    def __call__(self):
        return self.value


class _Library:
    def __init__(self, stamp=None):
        if stamp is not None:
            self.gh_runtime_sha256 = _Stamp(stamp)


class TestStamp(unittest.TestCase):
    """A library proves by content which runtime sources it was built from; a file time proves nothing, and a library
    named by GARMENT_HOST is held to the same proof."""

    def test_only_a_library_stamped_with_the_current_runtime_is_accepted(self):
        from garment import host as H
        H.check_stamp(_Library(H.runtime_sha256().encode()), "current.dll")
        with self.assertRaisesRegex(ValueError, "built from other runtime sources"):
            H.check_stamp(_Library(b"0" * 64), "older.dll")
        with self.assertRaisesRegex(ValueError, "carries no runtime stamp"):
            H.check_stamp(_Library(), "unstamped.dll")

    def test_the_build_stamps_the_library_by_the_rule_host_py_checks(self):
        import ctypes
        from garment import host as H
        if not LIBRARY:
            self.skipTest("needs the built garment_host library as the argument")
        H.check_stamp(ctypes.CDLL(str(LIBRARY)), LIBRARY)

    def test_c_geom_kernels_match_python_reference(self):
        import test_authoring as A
        from garment import body as B, colliders as Col, geom, sheet, sim
        if not LIBRARY:
            self.skipTest("needs the built garment_host library as the argument")
        prev_host, prev_noc = os.environ.get("GARMENT_HOST"), os.environ.get("GARMENT_NO_C")
        try:
            os.environ["GARMENT_HOST"] = str(LIBRARY)
            os.environ.pop("GARMENT_NO_C", None)
            geom._LIB, geom._TRIED = None, False
            self.assertTrue(geom.available())
            verts, faces = A.closed_cylinder(0.12, 0.0, 1.0, around=24, rows=12)
            # Overlapping closed parts (winding == 2 in overlap): oriented ray-winding must treat them as inside.
            ov_v = np.vstack([verts, verts + np.array([0.10, 0.0, 0.0])])
            ov_f = np.vstack([faces, faces + len(verts)])
            rng = np.random.default_rng(7)
            pts = rng.uniform([-0.25, -0.1, -0.25], [0.25, 1.1, 0.25], (80, 3))
            ov_pts = np.vstack([[[0.05, 0.5, 0.0], [0.0, 0.5, 0.0], [0.10, 0.5, 0.0], [-0.2, 0.5, 0.0]], pts])
            r = np.where(rng.random(len(pts)) < 0.2, 0.0, rng.uniform(0.002, 0.08, len(pts)))
            rim = np.zeros(len(faces), bool)
            rim[:6] = True
            c_w = B.winding(pts, verts[faces])
            c_in = geom.inside_closed(pts, verts, faces)
            c_ov_in = geom.inside_closed(ov_pts, ov_v, ov_f)
            c_bp = geom.body_penetration(pts, verts, faces, 0.002)
            c_f, c_b, c_d = geom.closest_surface(pts, verts, faces)
            c_rv_closed = B.reach_violation(pts, verts, faces, r, 0.006, None, closed=True)
            c_rv_rim = B.reach_violation(pts, verts, faces, r, 0.006, rim, closed=False)
            c_imp_p, c_imp_f = sheet.improve_mesh_quality(verts, faces, source_points=verts, iterations=3)
            c_imp0_p, c_imp0_f = sheet.improve_mesh_quality(verts, faces, source_points=None, iterations=3)
            open_v, open_f = A.tube(0.0, 0.12, 0.0, 0.8, around=16, rows=8)
            c_open_p, c_open_f = sheet.improve_mesh_quality(open_v, open_f, source_points=open_v, iterations=3)
            cone = Col.Cone(np.array([0.0, 0.1, 0.0]), np.array([0.0, 0.9, 0.0]), 0.14, 0.12)
            q_sample = rng.uniform([-0.15, 0.0, -0.15], [0.15, 1.0, 0.15], (400, 3))
            m_sample = rng.uniform(-0.004, 0.04, len(q_sample))
            area = np.full(len(verts), 0.001)
            c_gw = Col._give_way(cone, q_sample, m_sample, verts, area)
            # Edge cases: empty inputs, OOB face index, and degenerate (collapsed / collinear) triangles.
            self.assertEqual(len(geom.winding(np.zeros((0, 3)), verts[faces])), 0)
            self.assertEqual(len(geom.inside_closed(np.zeros((0, 3)), verts, faces)), 0)
            self.assertEqual(len(geom.reach_violation(np.zeros((0, 3)), verts, faces, np.zeros(0), 0.006)), 0)
            np.testing.assert_array_equal(
                geom.reach_violation(pts[:4], verts, np.zeros((0, 3), int), r[:4], 0.006, np.zeros(0, bool), closed=True),
                np.zeros(4))
            self.assertIsNone(geom.closest_surface(pts[:2], verts[:2], np.array([[0, 1, 5]], int)))
            used, gw_empty = geom.give_way(np.zeros(0), np.zeros(0), np.zeros(0), np.zeros(0), np.zeros(0),
                                           np.zeros(0), 0.5, 0.1, 0.1, Col.CUTS, 4)
            self.assertTrue(used and gw_empty is not None)
            deg_v = np.array([[0.0, 0.0, 0.0], [0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.5, 0.0, 0.0]], float)
            deg_f = np.array([[0, 1, 2], [0, 3, 2]], int)
            deg_q = np.array([[0.25, 0.5, 0.0], [2.0, 0.0, 0.0], [-1.0, 0.0, 0.0]], float)
            _, deg_b, deg_d = geom.closest_surface(deg_q, deg_v, deg_f)
            self.assertTrue(np.all(np.isfinite(deg_b)) and np.all(np.isfinite(deg_d)))
            np.testing.assert_allclose(deg_d, [0.5, 1.0, 1.0], atol=1e-12)
            # Compare against exact pure-Python fallback.
            os.environ["GARMENT_NO_C"] = "1"
            geom._LIB, geom._TRIED = None, False
            self.assertFalse(geom.available())
            p_w = B.winding(pts, verts[faces])
            p_ov_in = B.winding(ov_pts, ov_v[ov_f]) > 0.5
            p_f, p_b, p_d = sim.closest_surface_points(pts, verts, faces)
            p_bp = np.where((p_w > 0.5) & (p_d > 0.002), p_d, 0.0)
            p_rv_closed = B.reach_violation(pts, verts, faces, r, 0.006, None, closed=True)
            p_rv_rim = B.reach_violation(pts, verts, faces, r, 0.006, rim, closed=False)
            p_imp_p, p_imp_f = sheet.improve_mesh_quality(verts, faces, source_points=verts, iterations=3)
            p_imp0_p, p_imp0_f = sheet.improve_mesh_quality(verts, faces, source_points=None, iterations=3)
            p_open_p, p_open_f = sheet.improve_mesh_quality(open_v, open_f, source_points=open_v, iterations=3)
            p_gw = Col._give_way(cone, q_sample, m_sample, verts, area)
            np.testing.assert_allclose(c_w, p_w, atol=1e-12)
            np.testing.assert_array_equal(c_in, p_w > 0.5)
            np.testing.assert_array_equal(c_ov_in, p_ov_in)
            np.testing.assert_allclose(c_bp, p_bp, atol=1e-12)
            np.testing.assert_allclose(c_d, p_d, atol=1e-12)
            np.testing.assert_array_equal(c_imp_f, p_imp_f)
            np.testing.assert_allclose(c_imp_p, p_imp_p, atol=1e-12)
            np.testing.assert_array_equal(c_imp0_f, p_imp0_f)
            np.testing.assert_allclose(c_imp0_p, p_imp0_p, atol=1e-12)
            np.testing.assert_array_equal(c_open_f, p_open_f)
            np.testing.assert_allclose(c_open_p, p_open_p, atol=1e-12)
            c_pos = np.einsum("nk,nkj->nj", c_b, verts[faces[c_f]])
            p_pos = np.einsum("nk,nkj->nj", p_b, verts[faces[p_f]])
            np.testing.assert_allclose(c_pos, p_pos, atol=1e-11)
            np.testing.assert_allclose(np.maximum(c_rv_closed, 0.0), np.maximum(p_rv_closed, 0.0), atol=1e-12)
            np.testing.assert_allclose(np.maximum(c_rv_rim, 0.0), np.maximum(p_rv_rim, 0.0), atol=1e-12)
            self.assertEqual(c_gw is None, p_gw is None)
            if c_gw is not None:
                np.testing.assert_allclose(c_gw.a, p_gw.a, atol=1e-12)
                np.testing.assert_allclose(c_gw.b, p_gw.b, atol=1e-12)
                self.assertAlmostEqual(c_gw.ra, p_gw.ra, places=11)
                self.assertAlmostEqual(c_gw.rb, p_gw.rb, places=11)
        finally:
            os.environ.pop("GARMENT_HOST", None) if prev_host is None else os.environ.__setitem__("GARMENT_HOST", prev_host)
            os.environ.pop("GARMENT_NO_C", None) if prev_noc is None else os.environ.__setitem__("GARMENT_NO_C", prev_noc)
            geom._LIB, geom._TRIED = None, False


if __name__ == "__main__":
    if sys.argv[1:2] == ["--emit"]:
        Path(sys.argv[2]).write_bytes(sheet_over_cylinder())
    else:
        LIBRARY = sys.argv.pop(1) if len(sys.argv) > 1 else None
        unittest.main()
