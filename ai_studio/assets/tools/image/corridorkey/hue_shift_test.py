import unittest

import numpy as np
from PIL import Image, ImageDraw

from ai_studio.assets.tools.image.corridorkey.hue_shift import hue_rotate_180_rgb01, hue_shift_image


class HueRotate180Test(unittest.TestCase):
    """Core HSV math (numpy port of trick_run.py's cv2-based hue180)."""

    def test_magenta_rotates_to_green(self) -> None:
        magenta = np.array([[[1.0, 0.0, 1.0]]], dtype=np.float32)
        rotated = hue_rotate_180_rgb01(magenta)
        np.testing.assert_allclose(rotated[0, 0], [0.0, 1.0, 0.0], atol=1e-5)

    def test_green_rotates_to_magenta(self) -> None:
        green = np.array([[[0.0, 1.0, 0.0]]], dtype=np.float32)
        rotated = hue_rotate_180_rgb01(green)
        np.testing.assert_allclose(rotated[0, 0], [1.0, 0.0, 1.0], atol=1e-5)

    def test_grayscale_is_hue_stable(self) -> None:
        gray = np.array([[[0.4, 0.4, 0.4]]], dtype=np.float32)
        rotated = hue_rotate_180_rgb01(gray)
        np.testing.assert_allclose(rotated[0, 0], [0.4, 0.4, 0.4], atol=1e-5)

    def test_value_and_saturation_preserved(self) -> None:
        # An arbitrary tinted color: after rotation, S and V should be unchanged (only H moves).
        color = np.array([[[0.8, 0.3, 0.5]]], dtype=np.float32)
        rotated = hue_rotate_180_rgb01(color)
        self.assertAlmostEqual(float(color.max()), float(rotated.max()), places=5, msg="V (max channel) preserved")
        orig_delta = float(color.max() - color.min())
        rot_delta = float(rotated.max() - rotated.min())
        self.assertAlmostEqual(orig_delta, rot_delta, places=5, msg="S (chroma spread) preserved")


class HueShiftImageTest(unittest.TestCase):
    """File/Image-level shim: the magenta<->green round trip the corridorkey op relies on."""

    def test_round_trip_magenta_bg_to_green_and_back_bounded_drift(self) -> None:
        # A magenta-keyed sheet with a dark-ish subject blob (value-preserving hue rotation
        # must keep dark colors dark — see research_corridorkey_magenta_2026-07-05.md).
        width, height = 40, 30
        original = Image.new("RGB", (width, height), (255, 0, 255))
        ImageDraw.Draw(original).rectangle([10, 8, 28, 20], fill=(30, 90, 160))

        shifted_to_green = hue_shift_image(original)
        shifted_back = hue_shift_image(shifted_to_green)

        # The intermediate really reads as green where the source was magenta.
        bg_green = np.asarray(shifted_to_green.convert("RGB"))[0, 0]
        self.assertLess(int(bg_green[0]), 40, "R low after magenta->green shim")
        self.assertGreater(int(bg_green[1]), 200, "G high after magenta->green shim")
        self.assertLess(int(bg_green[2]), 40, "B low after magenta->green shim")

        # Round trip (rotate +180 twice = +360 = identity) lands back close to the original —
        # small drift only from the two float<->uint8 round trips, not from a value shift.
        orig_arr = np.asarray(original, dtype=np.int32)
        back_arr = np.asarray(shifted_back.convert("RGB"), dtype=np.int32)
        drift = np.abs(orig_arr - back_arr)
        self.assertLessEqual(int(drift.max()), 2, f"round-trip drift too high: max {int(drift.max())}")

    def test_preserves_alpha_byte_exact(self) -> None:
        width, height = 6, 4
        rgba = np.zeros((height, width, 4), dtype=np.uint8)
        rgba[..., 0] = 255  # R
        rgba[..., 2] = 255  # B -> flat magenta RGB
        rgba[..., 3] = np.arange(width * height, dtype=np.uint8).reshape(height, width)
        image = Image.fromarray(rgba, "RGBA")

        shifted = hue_shift_image(image)

        self.assertEqual(shifted.mode, "RGBA")
        shifted_arr = np.asarray(shifted)
        self.assertTrue(np.array_equal(shifted_arr[..., 3], rgba[..., 3]), "alpha must be byte-exact, never recomputed")
        self.assertFalse(np.array_equal(shifted_arr[..., :3], rgba[..., :3]), "RGB must actually change (hue rotated)")

    def test_no_alpha_source_stays_rgb(self) -> None:
        image = Image.new("RGB", (4, 4), (255, 0, 255))
        shifted = hue_shift_image(image)
        self.assertEqual(shifted.mode, "RGB")


if __name__ == "__main__":
    unittest.main()
