"""Verify single-source record_layout.h parity across C, GLSL, and Python."""
from pathlib import Path
import re
import sys
import unittest

import numpy as np

FEATURE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(FEATURE / "tools"))

from garment import cook, host, mesh  # noqa: E402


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

        row = mesh.pack(17, 2047, 5, 0.5, 0.3, 0.2, 0.8)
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

        glsl = (FEATURE / "shaders/garment/garment.glsl").read_text(encoding="utf-8")
        self.assertIn('#include "garment/record_layout.h"', glsl)
        for macro in ("GARMENT_PALETTE_LOC", "GARMENT_RECORD_TEXELS", "GARMENT_BIND_VMODE_BIT",
                      "GARMENT_BIND_ID_MASK", "GARMENT_BIND_WEIGHT_MASK", "GARMENT_BIND_WEIGHT_MAX"):
            self.assertIn(macro, glsl)

        records = np.zeros((2047, 3, 4), float)
        records[:, 2, 1] = 1.0  # qw = 1
        records[16, 0, :3] = [1.0, 2.0, 3.0]
        records[16, 1, :3] = [1.0, 2.0, 3.0]
        rest = np.array([[1.0, 2.0, 3.0]])
        single = np.array([mesh.pack(17, 0, 0, 1.0, 0.0, 0.0, 1.0)], dtype=np.uint16)
        out = host.render_positions(np.zeros((1, 3)), rest, single, records)
        np.testing.assert_allclose(out[0], [1.0, 2.0, 3.0], atol=1e-6)


if __name__ == "__main__":
    unittest.main()
