#!/usr/bin/env python3
"""Tests for the UI monkey's step choice and log watch."""

from __future__ import annotations

import os
import random
import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ui_monkey as um  # noqa: E402


SCREEN = (1000, 500)


def tree(nodes):
    return {"projection": "2d", "nodes": nodes}


def button(node_id, x=10.0, y=10.0, w=40.0, h=20.0, visible=True, enabled=True):
    return {"id": node_id, "role": "nt_button", "visible": visible, "enabled": enabled, "bounds": {"x": x, "y": y, "w": w, "h": h}}


class ButtonsTest(unittest.TestCase):
    def test_only_visible_enabled_buttons_with_a_box(self):
        nodes = [button(1), button(2, visible=False), button(3, enabled=False), button(4, w=0.0),
                 {"id": 5, "role": "nt_label", "visible": True, "enabled": True, "bounds": {"x": 0, "y": 0, "w": 9, "h": 9}}]
        self.assertEqual([n["id"] for n in um.buttons(tree(nodes))], [1])


class ChooserTest(unittest.TestCase):
    def steps(self, seed, count=120):
        chooser = um.Chooser(random.Random(seed), ["a", "b", "c"], ["E"])
        return [chooser.next(tree([button(1), button(2, x=100)]), SCREEN) for _ in range(count)]

    def test_a_seed_repeats_its_steps(self):
        self.assertEqual(self.steps(4), self.steps(4))
        self.assertNotEqual(self.steps(4), self.steps(5))

    def test_every_round_visits_each_window_and_the_bare_screen(self):
        opens = [s.get("scene", "") for s in self.steps(9, 400) if s["kind"] in ("scene_show", "close_modals")]
        self.assertGreaterEqual(len(opens), 4)
        self.assertEqual(sorted(opens[:4]), ["", "a", "b", "c"])

    def test_episodes_press_buttons_inside_the_window(self):
        kinds = [s["kind"] for s in self.steps(2, 400)]
        self.assertGreater(kinds.count("button"), kinds.count("scene_show") + kinds.count("close_modals"))

    def test_points_are_inside_the_button_or_the_screen(self):
        for step in self.steps(3, 400):
            if step["kind"] == "button":
                x, y = step["at"]
                left = 10 if step["id"] == 1 else 100
                self.assertTrue(left <= x <= left + 40 and 10 <= y <= 30, step)
            elif "at" in step:
                self.assertTrue(0 < step["at"][0] < SCREEN[0] and 0 < step["at"][1] < SCREEN[1], step)

    def test_no_button_falls_back_to_a_touch(self):
        chooser = um.Chooser(random.Random(1), [], ["E"])
        steps = [chooser.next(tree([]), SCREEN) for _ in range(60)]
        self.assertNotIn("button", [s["kind"] for s in steps])


class LogWatchTest(unittest.TestCase):
    def test_reports_only_new_matching_lines(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "game.log"
            log.write_text("INFO [ui] fine\nERROR [ui] clay error type=4\n", encoding="utf-8")
            watch = um.LogWatch(str(log), re.compile(um.DEFAULT_FAIL_PATTERN))
            self.assertEqual(watch.new_failures(), ["ERROR [ui] clay error type=4"])
            self.assertEqual(watch.new_failures(), [])
            with log.open("a", encoding="utf-8") as out:
                out.write("ERROR [http] fetch failed\nNT_ASSERT failed:\n")
            self.assertEqual(watch.new_failures(), ["NT_ASSERT failed:"])


class ViewportTest(unittest.TestCase):
    def test_hand_suffix(self):
        self.assertEqual(um.parse_viewport("p=390x844:hand"), um.Viewport("p", 390, 844, True))
        self.assertFalse(um.parse_viewport("d=1280x720").in_hand)


if __name__ == "__main__":
    unittest.main()
