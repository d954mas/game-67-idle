#!/usr/bin/env python3
"""Tests for the one-frame shot helper (no live game required)."""
from __future__ import annotations

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from devapi_client import DevApiError  # noqa: E402
from shot import ask, parse_step, ui_lines  # noqa: E402


class LoadingGame:
    def __init__(self, frames_to_load: int) -> None:
        self.left = frames_to_load

    def result(self, method, params):
        if self.left > 0:
            raise DevApiError("ui.tree failed: ui: context has not rendered a frame yet")
        return {"nodes": []}

    def wait_frames(self, frames):
        self.left -= frames


class ShotTest(unittest.TestCase):
    def test_steps_take_pairs_or_json(self):
        self.assertEqual(parse_step("ui.click id=title/new hold=2"), ("ui.click", {"id": "title/new", "hold": 2}))
        self.assertEqual(parse_step('time.step {"count": 3}'), ("time.step", {"count": 3}))
        self.assertEqual(parse_step("ping"), ("ping", {}))
        with self.assertRaises(ValueError):
            parse_step("ui.click title/new")

    def test_tree_keeps_only_elements_a_reader_can_name(self):
        node = {"visible": True, "enabled": True, "shown": {"x": 1.6, "y": 2, "w": 3, "h": 4}}
        lines = ui_lines({"nodes": [
            {**node, "id": 1, "id_string": "title/new"}, {**node, "id": 2}, {**node, "id": 3, "id_string": "Clay__X"},
            {**node, "id": 4, "id_string": "hidden", "visible": False}, {**node, "id": 5, "text": "Play", "enabled": False}]})
        self.assertEqual(lines, ["  [2,2,3,4] title/new", "  [2,2,3,4] disabled  'Play'"])

    def test_waits_for_the_first_screen(self):
        self.assertEqual(ask(LoadingGame(12), "ui.tree", {}), {"nodes": []})


if __name__ == "__main__":
    unittest.main()
