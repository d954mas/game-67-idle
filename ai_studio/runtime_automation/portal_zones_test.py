#!/usr/bin/env python3
"""Tests for the portal reserved-zone check."""

from __future__ import annotations

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import portal_zones as pz  # noqa: E402

PILL = {
    "id": "pill",
    "anchor": "top-left",
    "top_px": 24,
    "sizes": [
        {"max_frame_width_px": 1210, "width_px": 46, "height_px": 62},
        {"min_frame_width_px": 1211, "width_px": 92, "height_px": 64},
    ],
    "source": "test",
}


def tree(nodes, projection="2d"):
    return {"projection": projection, "nodes": nodes}


def leaf(id_string, x, y, w, h, **extra):
    node = {"id": len(id_string), "id_string": id_string, "child_count": 0, "visible": True, "bounds": {"x": x, "y": y, "w": w, "h": h}}
    node.update(extra)
    return node


class ZoneRectTest(unittest.TestCase):
    def test_narrow_frame_uses_small_pill(self):
        self.assertEqual(pz.zone_rect(PILL, 1210, 700), (0.0, 24.0, 46.0, 86.0))

    def test_wide_frame_uses_large_pill(self):
        self.assertEqual(pz.zone_rect(PILL, 1211, 700), (0.0, 24.0, 92.0, 88.0))

    def test_top_right_anchor_hugs_right_edge(self):
        zone = dict(PILL, anchor="top-right")
        self.assertEqual(pz.zone_rect(zone, 800, 600), (754.0, 24.0, 800.0, 86.0))

    def test_load_target_zones_reads_metadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "p.json").write_text(json.dumps({"metadata": {"reserved_zones": [PILL]}}), encoding="utf-8")
            Path(tmp, "q.json").write_text(json.dumps({"metadata": {}}), encoding="utf-8")
            self.assertEqual(pz.load_target_zones("p", Path(tmp))[0]["id"], "pill")
            self.assertEqual(pz.load_target_zones("q", Path(tmp)), [])
            with self.assertRaises(pz.PortalZoneError):
                pz.load_target_zones("missing", Path(tmp))

    def test_studio_poki_target_declares_a_zone(self):
        self.assertTrue(pz.load_target_zones("poki"))


class NodeMappingTest(unittest.TestCase):
    def test_bounds_keep_their_place_from_the_top(self):
        self.assertEqual(pz.node_window_rect({"x": 10, "y": 0, "w": 20, "h": 20}, 1), (10.0, 0.0, 30.0, 20.0))

    def test_device_pixels_shrink_to_window_pixels(self):
        self.assertEqual(pz.node_window_rect({"x": 10, "y": 100, "w": 20, "h": 40}, 2), (5.0, 50.0, 15.0, 70.0))

    def test_unmappable_screen_reports_error(self):
        nodes = [leaf("hud/coins", 0, 90, 10, 10)]
        self.assertIn("error", pz.check_tree(tree(nodes, projection="3d"), [PILL], 100, 100, fb_width=100))
        self.assertIn("error", pz.check_tree(tree(nodes), [PILL], 100, 100, fb_width=None))


class CheckTreeTest(unittest.TestCase):
    def test_reports_visible_leaf_in_zone(self):
        t = tree([
            leaf("hud/coins", 4, 30, 60, 30),           # inside the Pill
            leaf("hud/score", 500, 30, 60, 30),         # far right
            leaf("hud/hidden", 4, 30, 60, 30, visible=False),
            leaf("hud/panel", 0, 0, 640, 360, child_count=3),
            leaf("hud/empty", 4, 30, 0, 30),
        ])
        result = pz.check_tree(t, [PILL], 640, 360, fb_width=640)
        self.assertEqual([v["id_string"] for v in result["violations"]], ["hud/coins"])
        self.assertEqual(result["violations"][0]["zone"], "pill")

    def test_ignore_patterns_skip_decorative_leaves(self):
        t = tree([leaf("bg/backdrop", 0, 0, 640, 360), leaf("hud/coins", 4, 30, 60, 30)])
        result = pz.check_tree(t, [PILL], 640, 360, fb_width=640, ignore=["bg/*"])
        self.assertEqual([v["id_string"] for v in result["violations"]], ["hud/coins"])

    def test_window_wide_leaves_are_backdrops_not_violations(self):
        t = tree([
            leaf("shell", 0, 0, 640, 360),              # full-window root panel
            leaf("tutorial/scrim/top", 0, 0, 640, 60),  # full-width scrim band over the corner
            leaf("hud/pets", 4, 30, 60, 30),           # the button drawn over them still counts
        ])
        result = pz.check_tree(t, [PILL], 640, 360, fb_width=640)
        self.assertEqual([v["id_string"] for v in result["violations"]], ["hud/pets"])
        self.assertEqual(result["backdrops"], 2)

    def test_sub_pixel_edge_contact_is_not_an_overlap(self):
        self.assertFalse(pz.intersects((0.0, 85.98, 2.4, 324.0), (0.0, 24.0, 46.0, 86.0)))
        self.assertTrue(pz.intersects((0.0, 85.0, 2.4, 324.0), (0.0, 24.0, 46.0, 86.0)))

    def test_leaf_below_pill_is_clear(self):
        # Pill bottom is window y 86 at width 640; a leaf from y 90 down is clear.
        t = tree([leaf("hud/coins", 0, 90, 60, 30)])
        self.assertEqual(pz.check_tree(t, [PILL], 640, 360, fb_width=640)["violations"], [])

    def test_wide_breakpoint_catches_leaf_the_narrow_pill_misses(self):
        t = tree([leaf("hud/coins", 60, 50, 20, 20)])  # window x 60..80, y 50..70
        self.assertEqual(len(pz.check_tree(t, [PILL], 1280, 720, fb_width=1280)["violations"]), 1)
        t = tree([leaf("hud/coins", 60, 50, 20, 20)])
        self.assertEqual(pz.check_tree(t, [PILL], 1200, 720, fb_width=1200)["violations"], [])


if __name__ == "__main__":
    unittest.main()
