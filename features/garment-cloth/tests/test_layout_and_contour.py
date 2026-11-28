"""Verify single-source record_layout.h parity across C, GLSL, and Python, and test garment.contour standalone."""
from pathlib import Path
import re
import sys
import unittest

import numpy as np

FEATURE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(FEATURE / "tools"))

from garment import bind, contour, cook, transfer  # noqa: E402


def parse_layout_defines():
    text = (FEATURE / "include/garment/record_layout.h").read_text(encoding="utf-8")
    out = {}
    for m in re.finditer(r"^#define\s+(GARMENT_\w+)\s+(0x[0-9A-Fa-f]+|[0-9]+)u?\b", text, re.M):
        out[m.group(1)] = int(m.group(2), 0)
    return out


class LayoutParityTests(unittest.TestCase):
    def test_record_layout_matches_python_and_glsl(self):
        d = parse_layout_defines()
        self.assertEqual(d["GARMENT_RECORD_TEXELS"], 3)
        self.assertEqual(d["GARMENT_RECORD_FLOATS"], 12)
        self.assertEqual(d["GARMENT_PALETTE_MAX"], cook.PALETTE_MAX)
        self.assertEqual(d["GARMENT_BIND_ID_MASK"], (1 << d["GARMENT_BIND_ID_BITS"]) - 1)
        self.assertEqual(d["GARMENT_BIND_WEIGHT_MASK"], (1 << d["GARMENT_BIND_WEIGHT_BITS"]) - 1)
        self.assertEqual(d["GARMENT_BIND_WEIGHT_MAX"], d["GARMENT_BIND_WEIGHT_MASK"])

        # Round-trip pack() through the exact shifts/masks from record_layout.h and transfer.render_positions().
        row = bind.pack(17, 2047, 5, 0.5, 0.3, 0.2, 0.8)
        lo = int(row[0]) | (int(row[1]) << 16)
        hi = int(row[2]) | (int(row[3]) << 16)
        self.assertNotEqual(hi & d["GARMENT_BIND_VMODE_BIT"], 0)
        self.assertEqual((lo >> d["GARMENT_BIND_V0_SHIFT"]) & d["GARMENT_BIND_ID_MASK"], 17)
        self.assertEqual((lo >> d["GARMENT_BIND_V1_SHIFT"]) & d["GARMENT_BIND_ID_MASK"], 2047)
        self.assertEqual((hi >> d["GARMENT_BIND_V2_SHIFT"]) & d["GARMENT_BIND_ID_MASK"], 5)
        wsum = (((lo >> d["GARMENT_BIND_W0_SHIFT"]) & d["GARMENT_BIND_WEIGHT_MASK"]) +
                ((hi >> d["GARMENT_BIND_W1_SHIFT"]) & d["GARMENT_BIND_WEIGHT_MASK"]) +
                ((hi >> d["GARMENT_BIND_W2_SHIFT"]) & d["GARMENT_BIND_WEIGHT_MASK"]))
        self.assertAlmostEqual(wsum / d["GARMENT_BIND_WEIGHT_MAX"], 0.8, places=2)

        # Shader includes record_layout.h and uses its macros rather than magic numbers.
        glsl = (FEATURE / "shaders/garment/garment.glsl").read_text(encoding="utf-8")
        self.assertIn('#include "garment/record_layout.h"', glsl)
        for macro in ("GARMENT_PALETTE_LOC", "GARMENT_RECORD_TEXELS", "GARMENT_BIND_VMODE_BIT",
                      "GARMENT_BIND_ID_MASK", "GARMENT_BIND_WEIGHT_MASK", "GARMENT_BIND_WEIGHT_MAX"):
            self.assertIn(macro, glsl)

        # Transfer identity check with record layout offsets.
        records = np.zeros((2047, 3, 4), float)
        records[:, 2, 1] = 1.0  # qw = 1
        records[16, 0, :3] = [1.0, 2.0, 3.0]
        records[16, 1, :3] = [1.0, 2.0, 3.0]
        rest = np.array([[1.0, 2.0, 3.0]])
        single = np.array([bind.pack(17, 0, 0, 1.0, 0.0, 0.0, 1.0)], dtype=np.uint16)
        out = transfer.render_positions(np.zeros((1, 3)), rest, single, records)
        np.testing.assert_allclose(out[0], [1.0, 2.0, 3.0], atol=1e-6)


class ContourGeometryTests(unittest.TestCase):
    def test_stretch_lumps_and_contour(self):
        pts = np.array([[0, 0, 0], [0.2, 0, 0], [0.2, 0.2, 0], [0, 0.2, 0]], float)
        faces = np.array([[0, 1, 2], [0, 2, 3]])
        stretched, collapsed = contour.distorted(pts, pts * 1.5, faces, 1.2)
        self.assertEqual((stretched, collapsed), (2, 0))
        bends = contour.Bends(pts, faces)
        bent = pts.copy()
        bent[3, 2] = 0.1
        self.assertGreater(bends.excess_deg(bent, pts).max(), 15.0)
        self.assertIsNotNone(contour.lumps(bends.excess_deg(bent, pts), bends.length))
        view = contour.View((0.1, 0.1, 2.0), (0.1, 0.1, 0.0), 35.0, 320, 240)
        # Flat cloth quad at z = 0; tilted leg quad crosses z = 0 along x = 0.1 (leg in front for x < 0.1).
        cloth_tri = np.array([[[0.0, 0.0, 0.0], [0.2, 0.0, 0.0], [0.2, 0.2, 0.0]],
                              [[0.0, 0.0, 0.0], [0.2, 0.2, 0.0], [0.0, 0.2, 0.0]]])
        leg_tri = np.array([[[0.0, 0.0, 0.02], [0.2, 0.0, -0.02], [0.2, 0.2, -0.02]],
                            [[0.0, 0.0, 0.02], [0.2, 0.2, -0.02], [0.0, 0.2, 0.02]]])
        tri = np.concatenate([cloth_tri, leg_tri])
        groups = np.array([contour.CLOTH, contour.CLOTH, contour.LEG, contour.LEG])
        res, _ = contour.contour(tri, groups, np.array([[0.1, 0.02, 0.0]]), np.array([[0.1, 0.18, 0.0]]), view)
        self.assertGreater(res["body_contour_screen_px"], 0.0)


if __name__ == "__main__":
    unittest.main()
