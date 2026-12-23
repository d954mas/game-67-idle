#!/usr/bin/env python3
"""PNG read/write shared by the DevAPI capture and health tooling.

Writing needs only the standard library, so a capture works on any Python. Reading
uses Pillow from the Studio environment: undoing PNG filters in Python takes seconds a frame.
Capture-specific pixel munging (e.g. BGRA->RGB) stays in the capture layer.
"""

from __future__ import annotations

import io
import os
import struct
import zlib


PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
# IHDR payload layout: width, height, bit_depth, color_type, compression method,
# filter method, interlace method.
_IHDR_FORMAT = ">IIBBBBB"
# We only ever emit 8-bit truecolour without alpha (PNG colour type 2).
COLOR_TYPE_RGB = 2


class PngError(RuntimeError):
    pass


def png_chunk(kind: bytes, payload: bytes) -> bytes:
    """One PNG chunk: length + type + payload + CRC32(type + payload)."""
    return (
        struct.pack(">I", len(payload))
        + kind
        + payload
        + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)
    )


def encode_png_rgb(width: int, height: int, rgb: bytes) -> bytes:
    """Encode tightly-packed top-down 8-bit RGB pixels (no alpha) to PNG bytes."""
    stride = width * 3
    rows = []
    for y in range(height):
        rows.append(b"\x00" + rgb[y * stride : (y + 1) * stride])
    ihdr = struct.pack(_IHDR_FORMAT, width, height, 8, COLOR_TYPE_RGB, 0, 0, 0)
    return b"".join([
        PNG_SIGNATURE,
        png_chunk(b"IHDR", ihdr),
        png_chunk(b"IDAT", zlib.compress(b"".join(rows), 6)),
        png_chunk(b"IEND", b""),
    ])


def write_png_rgb(path: str, width: int, height: int, rgb: bytes) -> None:
    """Write 8-bit RGB pixels to a PNG file, creating parent dirs as needed."""
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "wb") as handle:
        handle.write(encode_png_rgb(width, height, rgb))


def bytes_per_pixel(color_type: int) -> int:
    if color_type == 0:
        return 1
    if color_type == 2:
        return 3
    if color_type == 6:
        return 4
    raise PngError(f"unsupported PNG color type: {color_type}")


def read_png(path: str) -> tuple[int, int, int, bytes]:
    """Decode an 8-bit PNG to (width, height, color_type, pixels).

    Supports colour types 0 (grey), 2 (RGB), 6 (RGBA); pixels are tightly packed
    at bytes_per_pixel(color_type) per pixel.
    """
    from PIL import Image

    with open(path, "rb") as handle:
        data = handle.read()
    if not data.startswith(PNG_SIGNATURE):
        raise PngError("not a PNG file")
    if data[12:16] != b"IHDR" or len(data) < 33:
        raise PngError("PNG missing IHDR")
    width, height, bit_depth, color_type, *_ = struct.unpack(_IHDR_FORMAT, data[16:29])
    # Pillow would silently narrow 16-bit colour to 8.
    if bit_depth != 8:
        raise PngError(f"unsupported PNG bit depth: {bit_depth}")
    bpp = bytes_per_pixel(color_type)
    try:
        with Image.open(io.BytesIO(data), formats=["PNG"]) as image:
            pixels = image.tobytes()
    except (OSError, SyntaxError, ValueError, zlib.error) as exc:
        raise PngError(f"PNG does not decode: {exc}") from exc
    if len(pixels) != width * height * bpp:
        raise PngError(f"bad PNG payload size: {len(pixels)} != {width * height * bpp}")
    return width, height, color_type, pixels
