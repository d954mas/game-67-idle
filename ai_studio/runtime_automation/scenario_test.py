#!/usr/bin/env python3
"""Tests for the scenario runner (no live game required)."""
from __future__ import annotations

import os
import sys
import tempfile
import unittest
from contextlib import contextmanager
from pathlib import Path
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scenario  # noqa: E402
from devapi_client import DevApiError  # noqa: E402
from scenario import Scenario, check_windows, load, load_windows, parse_step, ui_lines, wait_for_first_screen  # noqa: E402


class FakeGame:
    """Counts stepped frames; its button appears after `loading` of them."""

    def __init__(self, loading: int = 0) -> None:
        self.loading = loading
        self.stepped = 0
        self.drawing = True
        self.steps: list[tuple[int, bool]] = []
        self.calls: list[str] = []

    def result(self, method, params=None):
        self.calls.append(method)
        ready = self.stepped >= self.loading
        if method == "time.step":
            self.fast_forward(params["count"])
        if method == "ui.tree":
            if not ready:
                raise DevApiError("ui.tree failed: ui: context has not rendered a frame yet")
            return {"nodes": [{"visible": True, "id_string": "play"}]}
        if method == "ui.element" and not ready:
            raise DevApiError("ui.element: unknown or stale id")
        if method == "frame.current":
            return {"time": self.stepped / scenario.STEP_HZ}
        return {}

    def fast_forward(self, count):
        self.stepped += count
        self.steps.append((count, self.drawing))

    @contextmanager
    def rendering_off(self):
        self.drawing = False
        yield self
        self.drawing = True

    def endpoint_methods(self):
        return {"ping"}


class ScenarioTest(unittest.TestCase):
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

    def test_a_long_wait_draws_only_its_ends(self):
        game = FakeGame()
        Scenario(game, Path(".")).wait(10)
        self.assertEqual(game.stepped, 600)
        self.assertEqual([drawn for _, drawn in game.steps], [True, False, True])
        self.assertEqual(sum(count for count, drawn in game.steps if drawn), scenario.INPUT_FRAMES + scenario.DRAWN_FRAMES)

    def test_every_scenario_starts_at_the_same_game_time(self):
        for loading in (1, 40):
            game = FakeGame(loading)
            wait_for_first_screen(game)
            self.assertEqual(game.stepped, scenario.START_SECONDS * scenario.STEP_HZ)

    def test_a_game_without_the_engine_ui_starts_too(self):
        game = FakeGame()
        plain = game.result
        game.result = lambda method, params=None: (_ for _ in ()).throw(DevApiError("ui: no UI context registered")) if method == "ui.tree" else plain(method, params)
        wait_for_first_screen(game)
        self.assertEqual(game.stepped, scenario.START_SECONDS * scenario.STEP_HZ)

    def test_click_waits_for_the_element(self):
        game = FakeGame(loading=20)
        Scenario(game, Path(".")).click("play")
        self.assertGreaterEqual(game.stepped, 20)
        self.assertEqual(game.calls.count("ui.click"), 1)

    def test_a_missing_element_fails_with_what_is_on_screen(self):
        game = FakeGame()
        with mock.patch.object(scenario, "LOAD_TIMEOUT", -1), \
                mock.patch.object(Scenario, "do", side_effect=[DevApiError("unknown id"), {"nodes": [{"visible": True, "id_string": "play"}]}]), \
                self.assertRaisesRegex(DevApiError, "(?s)'shop' did not appear.*play"):
            Scenario(game, Path(".")).wait_for("shop")

    def test_a_minimized_game_is_back_before_the_shot(self):
        game, seen = FakeGame(), []
        views = iter([{"fb_width": 0}, {"fb_width": 640}])
        game.result = lambda method, params=None: seen.append(method) or (next(views) if method == "view" else {})
        game.capture_framebuffer = lambda output: seen.append("shot")
        lifts = iter([True, False])
        with mock.patch.object(scenario, "frame_is_flat", return_value=False), mock.patch.object(scenario.time, "sleep"):
            Scenario(game, Path("."), lift=lambda: next(lifts)).shot("title")
        self.assertEqual(seen, ["view", "view", "shot"])

    def test_video_names_the_missing_feature(self):
        with self.assertRaisesRegex(DevApiError, "features/game-recording"), Scenario(FakeGame(), Path(".")).video("clip"):
            pass

    def test_a_screen_is_compared_with_the_window_list(self):
        def node(key, parent=0, name="", role="", height=100):
            return {"id": key, "parent": parent, "id_string": name, "role": role, "visible": True, "bounds": {"x": 0, "y": 0, "w": 100, "h": height}}

        listed = {"shop/window": {"id": "shop/window"}, "maps/window": {"id": "maps/window", "scroll": "grows with every map"}}

        def screen(name, content):
            return {"nodes": [node(1, role="nt_modal"), node(2, 1, name), node(3, 2, role="nt_scroll"), node(4, 3, height=content)]}

        self.assertEqual(check_windows(screen("shop/window", 90), listed), ({"shop/window"}, []))
        self.assertEqual(check_windows(screen("maps/window", 300), listed), ({"maps/window"}, []))
        self.assertIn("shop/window scrolls", check_windows(screen("shop/window", 300), listed)[1][0])
        self.assertEqual(check_windows(screen("new/window", 300), listed), (set(), ["new/window is not in the list"]))
        self.assertIn("a modal window has no listed name", check_windows(screen("", 90), listed)[1][0])

    def test_rows_scroll_together_even_when_each_fits(self):
        rows = [{"id": 10 + i, "parent": 3, "id_string": "", "role": "", "visible": i < 2,
                 "bounds": {"x": 0, "y": 100 - 60 * i, "w": 100, "h": 60}} for i in range(6)]
        bar = {"id": 30, "parent": 3, "id_string": "", "role": "nt_scrollbar", "visible": True, "bounds": {"x": 0, "y": 0, "w": 5, "h": 400}}

        def screen(content):
            return {"nodes": [
                {"id": 2, "parent": 0, "id_string": "shop/window", "role": "", "visible": True, "bounds": {"x": 0, "y": 0, "w": 100, "h": 100}},
                {"id": 3, "parent": 2, "id_string": "", "role": "nt_scroll", "visible": True, "bounds": {"x": 0, "y": 0, "w": 100, "h": 100}}, *content]}

        listed = {"shop/window": {"id": "shop/window"}}
        self.assertEqual(len(check_windows(screen(rows), listed)[1]), 1)
        self.assertEqual(check_windows(screen([rows[0], bar]), listed)[1], [])

    def test_a_kit_sheet_goes_by_its_own_name(self):
        nodes = [{"id": 1, "parent": 0, "id_string": "", "role": "nt_modal", "visible": True, "bounds": {}},
                 {"id": 2, "parent": 1, "id_string": "shop/window/panel", "role": "", "visible": True, "bounds": {}}]
        self.assertEqual(check_windows({"nodes": nodes}, {"shop/window": {}}), ({"shop/window"}, []))

    def test_a_game_without_a_window_list_is_left_alone(self):
        self.assertIsNone(load_windows(Path("no/such/list.json")))

    def test_a_picture_of_another_size_fails(self):
        game = Scenario(mock.Mock(), Path("."), size="640x360")
        game.client.capture_framebuffer.return_value = "shot.png"
        with mock.patch("scenario.frame_is_flat", return_value=False), mock.patch("scenario.frame_size", return_value="1280x720"):
            with self.assertRaisesRegex(DevApiError, "1280x720, not 640x360"):
                game.shot("shop")
        self.assertEqual(scenario.parse_sizes("640x360,1920x1080"), ["640x360", "1920x1080"])

    def test_a_scenario_needs_run(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "empty.py"
            path.write_text("", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "no run"):
                load(path)


if __name__ == "__main__":
    unittest.main()
