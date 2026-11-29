import sys
import unittest
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from garment.body import Body, backstop as backstop_maps
from garment.cook import _tethers, cook_mesh
from garment.outfit import top_influences


POINTS = [[-0.5, 0, 0], [0.5, 0, 0], [0, 1, 0], [0, 0, 1]]
FACES = [[0, 1, 2], [1, 0, 3]]


class TestCook(unittest.TestCase):
    def test_top_influences_keep_four_and_renormalize(self):
        joints, values = top_influences([[0.1, 0.4, 0.2, 0.05, 0.25], [1, 0, 0, 0, 0]])
        self.assertEqual(joints[0].tolist(), [1, 4, 2, 0])
        np.testing.assert_allclose(values.sum(1), 1)
        self.assertEqual(joints[1].tolist(), [0, 0, 0, 0])

    def test_check_winding_before_writing(self):
        with self.assertRaisesRegex(ValueError, "winding"):
            cook_mesh("panel", POINTS, [[0, 1, 2], [0, 1, 3]], [0])

    def test_author_decides_whether_disconnected_free_parts_are_allowed(self):
        points = [[0, 0, 0], [0, 1, 0], [1, 1, 0], [0, 0, 1], [0, 1, 1], [1, 1, 1]]
        faces = [[0, 1, 2], [3, 4, 5]]
        with self.assertRaisesRegex(ValueError, "pins on each"):
            cook_mesh("arbitrary", points, faces, [0], wearable=True)
        cook_mesh("wearable_by_name_only", points, faces, [])

    def test_numpy_indices_work_and_bad_geometry_fails(self):
        cook_mesh("fold", POINTS, np.array(FACES), np.array([0, 1]), wearable=True)
        for faces in ([[0, 1, 1]], [[0, 1, -1]], [[0, 1, 9]], [[0, 1, 2], [2, 0, 1]]):
            with self.assertRaises(ValueError):
                cook_mesh("invalid", POINTS, faces, [])

    def test_max_distance_is_zero_exactly_on_the_pins(self):
        mesh = cook_mesh("fold", POINTS, FACES, [0, 1], wearable=True)
        self.assertTrue(np.all(mesh["max_distance"][[0, 1]] == 0) and np.all(mesh["max_distance"][[2, 3]] > 0))
        self.assertTrue(np.all(mesh["inv_area"] > 0))
        with self.assertRaisesRegex(ValueError, "zero on the pins"):
            cook_mesh("fold", POINTS, FACES, [0, 1], max_distance=[0, 0.1, 0.1, 0.1])

    def test_backstop_radius_follows_the_body_not_its_tessellation(self):
        def cylinder(around, rows, radius=0.1, sign=1):
            angle = np.linspace(0, 2 * np.pi, around, endpoint=False)
            y = np.linspace(-0.3, 0.3, rows)
            v = np.array([(radius * np.cos(a), h, radius * np.sin(a)) for h in y for a in angle])
            f = []
            for j in range(rows - 1):
                for i in range(around):
                    a, b, c, d = j * around + i, j * around + (i + 1) % around, (j + 1) * around + i, (j + 1) * around + (i + 1) % around
                    f += [(a, c, b), (b, c, d)] if sign > 0 else [(a, b, c), (b, d, c)]
            n = sign * v * [1, 0, 1] / radius
            return Body(v, np.array(f), n, np.zeros((len(v), 0)), [])

        def body_maps(points, faces, r, body, thickness):
            b, d, R, unfit = backstop_maps(points, faces, np.asarray(r) == 0, body, thickness)
            self.assertFalse(unfit.any())
            return b, np.column_stack([d, R])

        # A small sim patch 2 cm off the surface, facing the cylinder.
        grid = np.array([(0.12, y, z) for y in (-0.02, 0.0, 0.02) for z in (-0.02, 0.0, 0.02)])
        faces = np.array([(0, 3, 1), (1, 3, 4), (1, 4, 2), (2, 4, 5), (3, 6, 4), (4, 6, 7), (4, 7, 5), (5, 7, 8)])
        r = np.full(9, 0.05)
        radii = [body_maps(grid, faces, r, cylinder(*shape), 0.002)[1][:, 1] for shape in ((24, 13), (64, 41))]
        self.assertTrue(np.all(np.abs(radii[1] - 0.1) < 0.01) and np.all(np.isfinite(radii[0])))
        np.testing.assert_allclose(radii[0], radii[1], rtol=0.1)
        b, backstop = body_maps(grid, faces, r, cylinder(64, 41), 0.002)
        self.assertTrue(np.all(b[:, 0] < -0.9))  # toward the body
        np.testing.assert_allclose(backstop[:, 0], 0.018, atol=0.003)
        # Inside a tube the body is concave: the backstop takes its plane form.
        inner = np.array([(0.18, y, z) for y in (-0.02, 0.0, 0.02) for z in (-0.02, 0.0, 0.02)])
        self.assertTrue(np.all(np.isinf(body_maps(inner, faces, r, cylinder(64, 41, 0.2, -1), 0.002)[1][:, 1])))
        # A max distance of twice the limb radius reaches past the limb's side; the backstop stays the limb.
        for shape in ((24, 13), (64, 41)):
            np.testing.assert_allclose(body_maps(grid, faces, np.full(9, 0.2), cylinder(*shape), 0.002)[1][:, 1], 0.1,
                                       rtol=0.05)
        # Farther from the body than its authored r the backstop still knows the body: the runtime may grow r.
        np.testing.assert_allclose(body_maps(grid, faces, np.full(9, 0.01), cylinder(64, 41), 0.002)[1][:, 1], 0.1,
                                   rtol=0.05)

    def test_tether_path_follows_edges_and_leaves_free_islands(self):
        points = np.asarray([(0,0,0), (0,1,0), (1,1,0), (1,0,0), (0,0,2)])
        limits = _tethers(points, [(0,1), (1,2), (2,3)], [0], 1.1)
        self.assertEqual(0, limits[3][0])
        self.assertAlmostEqual(3 * 1.1, limits[3][1])
        self.assertEqual((-1, 0), limits[4])
        self.assertIsNone(cook_mesh("drape", POINTS, FACES, [], tether_slack=1.0)["tethers"])


def emit(out, name, mesh):
    """C initializers for the solver tests, which build no blob."""
    from garment_blob import _rest_geom, backstop_to_k, build_rest_basis

    def vector(values):
        return "{" + ",".join(f"{float(x):.9e}F" for x in values) + "}"

    def array(decl, rows):
        out.write(f"static const {decl} = {{\n" + ",\n".join(rows) + "\n};\n")

    rest = np.asarray(mesh["rest"], dtype=np.float64)
    r = np.asarray(mesh["max_distance"], dtype=np.float64)
    kin = int(np.count_nonzero(r == 0))
    assert np.all(r[:kin] == 0) and np.all(r[kin:] > 0), f"{name}: pins must precede free vertices"
    inv = np.asarray(mesh["inv_area"], dtype=np.float64).copy()
    inv[:kin] = 0.0
    edges = list(mesh["edges"])
    warp = [e for e in edges if e[6] == 0]
    weft = [e for e in edges if e[6] == 1]
    diag = [e for e in edges if e[6] == 2]
    ordered_e = warp + weft + diag
    hinges_w = [e for e in edges if e[3] >= 0 and e[6] == 0]
    hinges_o = [e for e in edges if e[3] >= 0 and e[6] != 0]
    ordered_h = hinges_w + hinges_o
    dk = backstop_to_k(mesh["backstop"])
    st_arr = np.array([(e[0], e[1], e[4]) for e in ordered_e], dtype=[("a", "<u2"), ("b", "<u2"), ("length", "<f4")])
    basis = build_rest_basis(rest, mesh["faces"], st_arr, len(warp))

    array(f"float {name}_rest[][3]", map(vector, rest))
    array(f"ClothFace {name}_faces[]", ("{%d,%d,%d}" % tuple(f) for f in mesh["faces"]))
    array(f"ClothStretchEdge {name}_edges[]", (f"{{{e[0]},{e[1]},{e[4]:.9e}F}}" for e in ordered_e))
    hinge_ref = "0"
    if ordered_h:
        hinge_ref = f"{name}_hinges"
        array(f"ClothBendHinge {hinge_ref}[]",
              (f"{{{e[0]},{e[1]},{e[2]},{e[3]},{e[5]:.9e}F,{_rest_geom(rest, e[0], e[1], e[2], e[3]):.9e}F}}"
               for e in ordered_h))
    out.write(f"static const float {name}_inv[] = {vector(inv)};\n")
    out.write(f"static const float {name}_r[] = {vector(r)};\n")
    array(f"ClothBackstop {name}_backstop[]", (f"{{{float(d):.9e}F,{float(k):.9e}F}}" for d, k in dk))
    array(f"ClothRestBasis {name}_basis[]",
          (f"{{{{{float(b['q0_inv'][0]):.9e}F,{float(b['q0_inv'][1]):.9e}F,{float(b['q0_inv'][2]):.9e}F,{float(b['q0_inv'][3]):.9e}F}},{int(b['ref_neighbor'])},0}}"
           for b in basis))
    tethers = "0"
    if mesh["tethers"] is not None:
        tethers = name + "_tethers"
        array(f"ClothTether {tethers}[]", (f"{{{pin},{length:.9e}F}}" for pin, length in mesh["tethers"]))
    out.write(f"static const ClothMesh {name} = {{{len(rest)}, {kin}, {len(mesh['faces'])}, "
              f"{len(ordered_e)}, {len(warp)}, {len(weft)}, {len(ordered_h)}, {len(hinges_w)}, "
              f"{name}_rest, {name}_inv, {name}_faces, {name}_edges, {hinge_ref}, {tethers}, {name}_r, {name}_backstop, {name}_basis}};\n")


if __name__ == "__main__":
    if sys.argv[1:2] == ["--emit"]:
        with Path(sys.argv[2]).open("w", encoding="ascii", newline="\n") as out:
            emit(out, "fold", cook_mesh("fold", POINTS, FACES, [0, 1, 2], wearable=True))
            emit(out, "seam", cook_mesh("seam", POINTS[:3], FACES[:1], [0, 1], wearable=True, tether_slack=1.0))
            emit(out, "small_seam", cook_mesh("small_seam", np.asarray(POINTS[:3]) * 0.055, FACES[:1], [0, 1], wearable=True))
            # A 0.4 m square hanging in the XY plane, its top row (j=0) pinned at indices 0..n-1.
            n = 9
            grid = [(-0.2 + 0.4 * i / (n - 1), 0.4 * (n - 1 - j) / (n - 1), 0.0) for j in range(n) for i in range(n)]
            cells = [(j * n + i, j * n + i + 1, (j + 1) * n + i, (j + 1) * n + i + 1) for j in range(n - 1) for i in range(n - 1)]
            tris = [t for a, b, c, d in cells for t in ((a, c, d), (a, d, b))]
            emit(out, "panel", cook_mesh("panel", grid, tris, list(range(n)), wearable=True, tether_slack=1.05))
    else:
        unittest.main()
