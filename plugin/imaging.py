"""Convert images to the raw RGB565 the device blits directly.

Doing the decode and scaling on the host means a gadget needs no JPEG/PNG
decoder and no scratch memory beyond its framebuffer. Requires Pillow; without
it image delivery degrades to a text notice.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass


@dataclass(frozen=True)
class DeviceImage:
    width: int
    height: int
    rgb565: bytes  # little-endian, row-major


# The picture formats Pillow may decode here: what agents, cameras and Hermes avatars produce.
# Naming them keeps the rest, JPEG 2000 among them, away from Pillow's decoders (GHSA-78g4-xqwv-q3g8).
FORMATS = ("PNG", "JPEG", "GIF", "WEBP", "BMP")


def pillow_available() -> bool:
    try:
        import PIL.Image  # noqa: F401
    except ImportError:
        return False
    return True


def to_rgb565(source, max_width: int, max_height: int) -> DeviceImage:
    """``source`` is a path or a file-like object."""
    from PIL import Image, ImageOps

    with Image.open(source, formats=FORMATS) as img:
        img = ImageOps.exif_transpose(img)
        if img.mode in ("RGBA", "LA", "P"):
            img = img.convert("RGBA")
            bg = Image.new("RGBA", img.size, (0, 0, 0, 255))
            bg.alpha_composite(img)
            img = bg
        img = img.convert("RGB")
        img.thumbnail((max_width, max_height), Image.Resampling.LANCZOS)
        return DeviceImage(img.width, img.height, rgb565_bytes(img))


def rgb565_bytes(img) -> bytes:
    """An RGB Pillow image as little-endian, row-major RGB565."""
    raw = img.tobytes()
    out = bytearray(img.width * img.height * 2)
    for i in range(img.width * img.height):
        r, g, b = raw[3 * i], raw[3 * i + 1], raw[3 * i + 2]
        struct.pack_into("<H", out, 2 * i, ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3))
    return bytes(out)
