#!/usr/bin/env python3
"""Tests for the shared PNG codec."""

from __future__ import annotations

import os
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from png_io import (  # noqa: E402
    PNG_SIGNATURE,
    PngError,
    bytes_per_pixel,
    encode_png_rgb,
    png_chunk,
    read_png,
    write_png_rgb,
)


def _ihdr(width: int, height: int, color_type: int) -> bytes:
    return struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)


def _png_from_scanlines(width: int, height: int, color_type: int, scanlines: bytes) -> bytes:
    """Assemble a PNG whose IDAT is the given pre-filtered scanline bytes."""
    return b"".join([
        PNG_SIGNATURE,
        png_chunk(b"IHDR", _ihdr(width, height, color_type)),
        png_chunk(b"IDAT", zlib.compress(scanlines, 6)),
        png_chunk(b"IEND", b""),
    ])


class EncodeRoundTrip(unittest.TestCase):
    def test_encode_rgb_then_read_back_is_lossless(self) -> None:
        width, height = 3, 2
        rgb = bytes(range(width * height * 3))  # 18 distinct-ish bytes
        png = encode_png_rgb(width, height, rgb)
        self.assertTrue(png.startswith(PNG_SIGNATURE))
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "nested", "out.png")  # parent must be created
            write_png_rgb(path, width, height, rgb)
            self.assertTrue(os.path.exists(path))
            w, h, color_type, pixels = read_png(path)
        self.assertEqual((w, h, color_type), (width, height, 2))
        self.assertEqual(pixels, rgb)

    def test_write_png_rgb_creates_parent_dirs(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "a", "b", "c.png")
            write_png_rgb(path, 1, 1, b"\x10\x20\x30")
            self.assertTrue(os.path.exists(path))


def _decode(png: bytes) -> tuple[int, int, int, bytes]:
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "image.png")
        with open(path, "wb") as handle:
            handle.write(png)
        return read_png(path)


class FilterDecode(unittest.TestCase):
    def test_every_filter_type_decodes(self) -> None:
        row0 = b"\x00" + bytes([10, 20, 30, 40, 50, 60])
        for filter_type, expected in (
            (0, [1, 2, 3, 4, 5, 6]),
            (1, [1, 2, 3, 5, 7, 9]),
            (2, [11, 22, 33, 44, 55, 66]),
            (3, [6, 12, 18, 27, 36, 45]),
            (4, [11, 22, 33, 44, 55, 66]),
        ):
            with self.subTest(filter_type=filter_type):
                png = _png_from_scanlines(2, 2, 2, row0 + bytes([filter_type, 1, 2, 3, 4, 5, 6]))
                self.assertEqual(_decode(png), (2, 2, 2, row0[1:] + bytes(expected)))


class ColorTypes(unittest.TestCase):
    def test_bytes_per_pixel(self) -> None:
        self.assertEqual(bytes_per_pixel(0), 1)
        self.assertEqual(bytes_per_pixel(2), 3)
        self.assertEqual(bytes_per_pixel(6), 4)

    def test_bytes_per_pixel_rejects_unsupported(self) -> None:
        with self.assertRaises(PngError):
            bytes_per_pixel(3)  # indexed/palette not supported

    def test_decode_grey(self) -> None:
        png = _png_from_scanlines(3, 1, 0, b"\x00" + bytes([10, 128, 240]))
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "grey.png")
            with open(path, "wb") as handle:
                handle.write(png)
            w, h, color_type, pixels = read_png(path)
        self.assertEqual((w, h, color_type), (3, 1, 0))
        self.assertEqual(pixels, bytes([10, 128, 240]))

    def test_decode_rgba(self) -> None:
        png = _png_from_scanlines(1, 1, 6, b"\x00" + bytes([1, 2, 3, 4]))
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "rgba.png")
            with open(path, "wb") as handle:
                handle.write(png)
            w, h, color_type, pixels = read_png(path)
        self.assertEqual((w, h, color_type), (1, 1, 6))
        self.assertEqual(pixels, bytes([1, 2, 3, 4]))


class ErrorPaths(unittest.TestCase):
    def test_broken_files_raise_png_error(self) -> None:
        good = encode_png_rgb(8, 8, bytes(range(192)))
        deep = bytearray(good)
        deep[24] = 16
        for name, png in (
            ("not a png", b"not a png"),
            ("header only", good[:20]),
            ("cut pixel data", good[:-30]),
            ("too few rows", _png_from_scanlines(5, 5, 2, b"\x00\x01\x02")),
            ("unknown filter", _png_from_scanlines(1, 1, 2, b"\x09\x00\x00\x00")),
            ("16-bit", bytes(deep)),
        ):
            with self.subTest(name), self.assertRaises(PngError):
                _decode(png)


if __name__ == "__main__":
    unittest.main()
