"""Stand-ins for update images: firmware.bin (the headers and tags the update path reads, then filler),
and an HGIMG1 image laid out byte by byte as docs/protocol.md describes it."""

from __future__ import annotations

import random
import struct


def fake_image(*, board: str | None = "sim-320x240", version: str = "0.2.0", project: str = "hermes_gadget",
               size: int = 150_000, seed: int = 1) -> bytes:
    data = bytearray(random.Random(seed).randbytes(size))
    data[0] = 0xE9                                   # esp_image_header_t.magic
    data[1:32] = bytes(31)
    struct.pack_into("<I", data, 32, 0xABCD5432)     # esp_app_desc_t.magic_word
    data[36:256] = bytes(220)
    data[48:48 + len(version)] = version.encode()    # esp_app_desc_t.version
    data[80:80 + len(project)] = project.encode()    # esp_app_desc_t.project_name
    if board:
        tag = b"HGBOARD=" + board.encode() + b"\0"   # firmware/esp32/main/board.cpp
        data[4096:4096 + len(tag)] = tag
    return bytes(data)


def fake_hgimg(*, board: bytes = b"sim-320x240", version: bytes = b"0.2.0", payload: bytes | None = None,
               magic: bytes = b"HGIMG1\0\0", length: int | None = None) -> bytes:
    """An HGIMG1 image; ``board`` and ``version`` are the raw field contents, zero-padded here."""
    payload = random.Random(2).randbytes(40_000) if payload is None else payload
    version, board = version[:32], board[:64]       # a field no zero byte ends fills its 32 or 64 bytes
    head = bytearray(108)
    head[0:8] = magic                                # "HGIMG1" and two zero bytes
    head[8:8 + len(version)] = version               # bytes 8 to 40: the version
    head[40:40 + len(board)] = board                 # bytes 40 to 104: the board
    head[104:108] = (len(payload) if length is None else length).to_bytes(4, "little")
    return bytes(head) + payload
