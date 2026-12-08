"""The face generator: `hermes_gadget.face` and the `hermes-gadget face` command.

The mascot command must reproduce `firmware/core/src/mascot_data.cpp`, byte for
byte, because that file is what the firmware ships.
"""

from __future__ import annotations

import os
import re
import shlex
import struct
import subprocess
import sys
from pathlib import Path

import pytest

pytest.importorskip("PIL", reason="the face command needs Pillow (the images extra)")

from hermes_gadget import cli, face  # noqa: E402  (after the Pillow guard)
from hermes_gadget_plugin import face as profile_faces  # noqa: E402

REPO = Path(__file__).resolve().parents[1]
SHIPPED = REPO / "firmware" / "core" / "src" / "mascot_data.cpp"
MASTER = REPO / "assets" / "mascot" / "nous-girl-white-1024.png"
EXPECTED = {64: 512, 96: 1152, 144: 2592, 192: 4608}


def generate_mascot(tmp_path: Path) -> str:
    face.write_mascot(out=tmp_path / "mascot_data.cpp", preview_path=tmp_path / "preview.png")
    return (tmp_path / "mascot_data.cpp").read_text()


def arrays(text: str) -> dict[str, bytes]:
    out = {}
    for name, declared, body in re.findall(r"const uint8_t (k\w+)\[(\d+)\] = \{(.*?)\};", text, re.S):
        out[name] = bytes(int(v, 16) for v in re.findall(r"0x([0-9a-f]{2})", body))
        assert len(out[name]) == int(declared), f"{name} declares {declared} bytes"
    return out


def test_frames_are_well_formed(tmp_path):
    text = generate_mascot(tmp_path)
    data = arrays(text)
    assert len(data) == 12, "three frames at four sizes"
    for size, nbytes in EXPECTED.items():
        for frame in ("Idle", "Blink", "Talk"):
            assert len(data[f"k{frame}{size}"]) == nbytes
    assert "const Anchors kAnchors = {" in text and "};" in text


def test_the_mascot_blinks_and_talks(tmp_path):
    """A blink frame equal to idle would be a silent failure: nothing to see."""
    data = arrays(generate_mascot(tmp_path))
    for size in EXPECTED:
        for frame in ("Blink", "Talk"):
            assert any(a != b for a, b in zip(data[f"kIdle{size}"], data[f"k{frame}{size}"])), size


def test_the_blink_is_big_enough_to_see():
    """The numbers the docs quote: 226 bits on a blink and 16 on talk at 192 px, the size the screen draws."""
    master = face.load_master(MASTER)
    frames = face.mascot_frames(master)
    idle = face.to_bits(frames["idle"], 192)
    changed = {frame: sum(bin(a ^ b).count("1") for a, b in zip(idle, face.to_bits(frames[frame], 192)))
               for frame in ("blink", "talk")}
    assert changed == {"blink": 226, "talk": 16}


def test_measured_geometry_lands_on_the_mascots_features():
    """Fractions taken from the artwork must land where its features are.

    These are the coordinates tools/gen_mascot.py used, so they pin the maths to
    the art the firmware ships. The two eyes need their own boxes: the far eye is
    a third the width of the near one and sits lower.
    """
    master = face.load_master(MASTER)
    alpha = master.getchannel("A")
    opts = face.Options(
        eye_left=(0.2197, 0.4602, 0.0482, 0.0746), eye_right=(0.3826, 0.4349, 0.1404, 0.0835),
        mouth_x=0.2562, mouth_y=0.6133, mouth_w=0.0493, mouth_h=0.0258,
        ear_cup=(0.634, 0.280), think_dot=(0.847, 0.091))
    geo = face.measure(alpha, opts)

    assert geo["mouth"] == (246, 622, 292, 648)
    for side, want in (("left", (235, 481)), ("right", (387, 456))):
        box = geo[side]
        got = ((box[0] + box[2]) / 2, (box[1] + box[3]) / 2)
        assert abs(got[0] - want[0]) <= 2 and abs(got[1] - want[1]) <= 2, (side, got, want)
    assert tuple(round(v) for v in geo["ear_cup"]) == (622, 300)
    assert tuple(round(v) for v in geo["think_dot"]) == (820, 110)


def test_mask_bright_keys_art_out_of_a_flat_background(tmp_path):
    Image = pytest.importorskip("PIL.Image")
    src = tmp_path / "flat.png"
    img = Image.new("RGB", (200, 200), (0, 0, 0))
    for x in range(60, 140):
        for y in range(60, 140):
            img.putpixel((x, y), (255, 255, 255))
    img.save(src)

    master = face.load_master(src, mask="bright")
    box = face.ink_box(master.getchannel("A"))
    scale = 1024 / 200  # the art is fitted to a 1024 square
    assert abs(box[0] - 60 * scale) < 12 and abs(box[2] - 139 * scale) < 12
    assert abs(box[1] - 60 * scale) < 12 and abs(box[3] - 139 * scale) < 12


def test_a_picture_without_transparency_says_so(tmp_path):
    Image = pytest.importorskip("PIL.Image")
    src = tmp_path / "opaque.png"
    Image.new("RGB", (64, 64), (10, 10, 10)).save(src)

    with pytest.raises(SystemExit) as exc:
        face.load_master(src, mask="alpha")
    assert "--mask bright" in str(exc.value)


def test_the_command_generates_the_mascot(tmp_path):
    out = tmp_path / "mascot_data.cpp"
    assert cli.main(["face", "--out", str(out), "--preview", str(tmp_path / "p.png")]) == 0
    assert out.read_text() == SHIPPED.read_text()
    # The same bytes on every OS: forward slashes in the header and LF line endings, even on Windows.
    raw = out.read_bytes()
    assert b"\r" not in raw and b"from assets/mascot/nous-girl-white-1024.png" in raw


def test_the_mascot_has_a_geometry_check_too(tmp_path):
    check = tmp_path / "check.png"
    assert cli.main(["face", "--out", str(tmp_path / "m.cpp"), "--preview", str(tmp_path / "p.png"),
                     "--check", str(check)]) == 0
    assert check.exists()


def test_a_face_file_carries_the_firmwares_frames_then_its_anchors(tmp_path):
    out = tmp_path / "gadget-face.bin"
    assert cli.main(["face", "--out", str(out), "--preview", str(tmp_path / "p.png")]) == 0
    shipped = SHIPPED.read_text()
    data = arrays(shipped)
    bits = b"".join(data[f"k{frame}{size}"] for size in EXPECTED for frame in ("Idle", "Blink", "Talk"))
    anchors = [int(v) for v in re.findall(r"-?\d+", re.search(r"kAnchors = (.*);", shipped).group(1))]
    assert out.read_bytes() == bits + struct.pack("<10h", *anchors)
    assert len(bits) + 20 == profile_faces.FACE_BYTES


def test_a_face_files_anchors_stay_on_the_bitmap():
    """The device refuses a face with an anchor off the bitmap, so one drawn past an edge is held to it."""
    from PIL import Image

    blank = Image.new("L", (face.MASTER_SIZE, face.MASTER_SIZE), 0)
    geo = {"ear_cup": (-50, 300), "mouth_pt": (500, 1100), "think_dot": (800, 100), "eyes_rows": (400, 500),
           "mouth_rows": (980, 1100)}
    data = profile_faces.pack(dict.fromkeys(face.FRAMES, blank), geo)
    assert struct.unpack("<10h", data[-20:]) == (0, 293, 488, 1000, 781, 98, 391, 488, 957, 1000)


def _disc(path: Path, ink: tuple, paper: tuple) -> Path:
    """An original drawing: a filled disc with two eye holes."""
    from PIL import Image, ImageDraw

    img = Image.new("RGB", (300, 300), paper)
    draw = ImageDraw.Draw(img)
    draw.ellipse((50, 40, 250, 260), fill=ink)
    draw.ellipse((100, 110, 130, 140), fill=paper)
    draw.ellipse((170, 110, 200, 140), fill=paper)
    img.save(path)
    return path


def test_an_avatar_becomes_light_ink_whichever_way_it_is_drawn(tmp_path):
    """The screen draws light on dark: dark art on white and white art on dark give the same face."""
    dark_on_light = profile_faces.from_picture(_disc(tmp_path / "a.png", (20, 20, 20), (250, 250, 250)))
    light_on_dark = profile_faces.from_picture(_disc(tmp_path / "b.png", (240, 240, 240), (10, 10, 10)))
    idle192 = slice(-20 - 3 * 4608, -20 - 2 * 4608)
    ink = sum(bin(b).count("1") for b in dark_on_light[idle192])
    assert 0.3 < ink / (192 * 192) < 0.6, "the disc, not the paper around it"
    differ = sum(bin(a ^ b).count("1") for a, b in zip(dark_on_light[idle192], light_on_dark[idle192]))
    assert differ < 0.01 * ink  # the same disc, give or take its antialiased edge


def test_a_replaced_avatar_gets_a_new_face_even_with_the_same_size_and_time(tmp_path):
    """A face is named by the picture's bytes, so a restored or copied avatar with the old metadata
    still gets its own face."""
    from PIL import Image

    home = tmp_path / "ops"
    (home / "assets").mkdir(parents=True)
    avatar = home / "assets" / "avatar.png"
    # Uncompressed (BMP bytes under the avatar's name), so both pictures have the same size.
    Image.open(_disc(tmp_path / "a.png", (240, 240, 240), (10, 10, 10))).save(avatar, format="BMP")
    before = profile_faces.for_profile(home)
    before.load()
    stat = avatar.stat()
    Image.open(_disc(tmp_path / "b.png", (240, 240, 240), (120, 10, 10))).save(avatar, format="BMP")
    os.utime(avatar, ns=(stat.st_atime_ns, stat.st_mtime_ns))
    assert (avatar.stat().st_size, avatar.stat().st_mtime_ns) == (stat.st_size, stat.st_mtime_ns)
    after = profile_faces.for_profile(home)
    assert after.hash != before.hash
    assert after.load() == profile_faces.from_picture(avatar) != before.load()


def test_a_face_file_and_an_avatar_never_share_a_hash(tmp_path):
    """A face file whose bytes are an avatar's hash input still gets a hash of its own."""
    source = bytes(profile_faces.FACE_BYTES - len(profile_faces.AVATAR_DRAWING))
    with_file, with_avatar = tmp_path / "file", tmp_path / "avatar"
    (with_avatar / "assets").mkdir(parents=True)
    with_file.mkdir()
    (with_file / profile_faces.FACE_FILE).write_bytes(profile_faces.AVATAR_DRAWING + source)
    (with_avatar / "assets" / "avatar.png").write_bytes(source)
    assert profile_faces.for_profile(with_file).hash != profile_faces.for_profile(with_avatar).hash


PINNED_DRAWING = "788c2b3a73475e59"  # from_picture's drawing of _disc's light disc, with Pillow 12.3
PINNED_TRANSPARENT_DRAWING = "eb09c14f03399765"  # and of _smiling_disc, antialiased, on transparency


def test_the_avatar_drawing_is_pinned_to_its_version(tmp_path):
    """A different drawing from the same picture must come with a new AVATAR_DRAWING, or devices that
    hold the old drawing keep it. One picture is opaque, the other transparent with soft edges."""
    drawn = profile_faces.digest(profile_faces.from_picture(_disc(tmp_path / "a.png", (240, 240, 240), (10, 10, 10))))
    transparent = profile_faces.digest(profile_faces.from_picture(_smiling_disc(tmp_path / "b.png", scale=4)))
    assert (profile_faces.AVATAR_DRAWING, drawn, transparent) == (
        b"hermes-gadget avatar 2\n", PINNED_DRAWING, PINNED_TRANSPARENT_DRAWING), (
        "from_picture draws differently: bump AVATAR_DRAWING in plugin/face.py, then record the new digests here")


@pytest.mark.parametrize("body, drawn", [((255, 255, 255), "eb09c14f03399765"), ((0, 51, 204), "b45b7d3fbc867878")],
                         ids=["white", "blue"])
def test_a_cartoon_on_transparency_converts_as_before_the_one_colour_fallback(tmp_path, body, drawn):
    """Only a drawing with nearly nothing on either side of the cut takes the fallback: a cartoon with
    features converts exactly as f0a6b71's converter drew it (these digests come from that converter)."""
    face = profile_faces.from_picture(_smiling_disc(tmp_path / "avatar.png", scale=4, body=body))
    assert profile_faces.digest(face) == drawn


@pytest.mark.parametrize("eye_radius, drawn", [(7, "e3bb93e9649e7be6"), (10, "4267e3c778eb4bb9"),
                                                (14, "3a158facbc3d6347")])
def test_a_dark_cartoon_with_small_light_features_converts_as_before(tmp_path, eye_radius, drawn):
    """Little of it crosses the cut, but it isn't one colour, so it keeps f0a6b71's drawing (these digests come
    from that converter) instead of becoming a solid disc."""
    from PIL import Image, ImageDraw

    path, r = tmp_path / "avatar.png", eye_radius
    img = Image.new("RGBA", (300, 300), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)
    draw.ellipse((30, 30, 270, 270), fill=(20, 20, 20, 255))
    for cx in (100, 200):
        draw.ellipse((cx - r, 105 - r, cx + r, 105 + r), fill=(255, 255, 255, 255))
    draw.arc((110, 150, 190, 205), 20, 160, fill=(255, 255, 255, 255), width=4)
    img.save(path)
    assert profile_faces.digest(profile_faces.from_picture(path)) == drawn


def test_profiles_that_are_gone_leave_no_faces_behind(tmp_path, monkeypatch):
    import gc
    import shutil
    import tracemalloc

    monkeypatch.setattr(profile_faces, "from_picture", lambda path: bytes(profile_faces.FACE_BYTES))
    tracemalloc.start()
    try:
        start = tracemalloc.get_traced_memory()[0]
        for i in range(40):
            home = tmp_path / f"p{i}"
            (home / "assets").mkdir(parents=True)
            (home / "assets" / "avatar.png").write_bytes(b"picture %d" % i)
            profile_faces.for_profile(home).load()
            shutil.rmtree(home)
        gc.collect()
        assert tracemalloc.get_traced_memory()[0] - start < 200_000  # forty kept faces would hold over 1 MB
    finally:
        tracemalloc.stop()


def _smiling_disc(path: Path, scale: int = 1, body=(255, 255, 255), features=(0, 0, 0)) -> Path:
    """Original art on a transparent canvas: a disc with eyes and a smile, white on black unless told
    otherwise. With ``scale`` above 1 it is drawn that much larger and scaled down, so its edges are
    antialiased."""
    from PIL import Image, ImageDraw

    s, body, features = scale, body + (255,), features + (255,)
    img = Image.new("RGBA", (300 * s, 300 * s), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)
    draw.ellipse((30 * s, 30 * s, 270 * s, 270 * s), fill=body)
    draw.ellipse((85 * s, 85 * s, 125 * s, 125 * s), fill=features)
    draw.ellipse((175 * s, 85 * s, 215 * s, 125 * s), fill=features)
    draw.arc((90 * s, 130 * s, 210 * s, 230 * s), 20, 160, fill=features, width=12 * s)
    if s > 1:
        img = img.resize((300, 300), Image.Resampling.LANCZOS)
    img.save(path)
    return path


def _ink_at(face: bytes, size: int, x: float, y: float) -> bool:
    """Whether the idle frame at ``size`` px has ink at (x, y), as fractions of the picture."""
    offset = sum(3 * s * s // 8 for s in profile_faces.SIZES if s < size)
    col, row = int(x * size), int(y * size)
    return bool(face[offset + row * size // 8 + col // 8] >> (7 - col % 8) & 1)


@pytest.mark.parametrize("body", [(255, 255, 255), (0, 51, 204), (106, 13, 173)], ids=["white", "blue", "purple"])
def test_a_drawing_with_features_on_a_transparent_background_keeps_them(tmp_path, body):
    """A cartoon with dark eyes and a dark mouth keeps them as holes in its body."""
    features = (0, 0, 0)
    face = profile_faces.from_picture(_smiling_disc(tmp_path / "avatar.png", body=body, features=features))
    for size in (64, 192):
        assert _ink_at(face, size, 70 / 300, 160 / 300), f"{size} px: the cheek is ink"
        assert not _ink_at(face, size, 105 / 300, 105 / 300), f"{size} px: the left eye is a hole"
        assert not _ink_at(face, size, 195 / 300, 105 / 300), f"{size} px: the right eye is a hole"
        assert not _ink_at(face, size, 150 / 300, 228 / 300), f"{size} px: the mouth is a hole"
        assert not _ink_at(face, size, 5 / 300, 5 / 300), f"{size} px: the transparent corner is no ink"


@pytest.mark.parametrize("mouth_right", [225, 230])
def test_a_large_dark_mouth_stays_a_hole_in_the_body(tmp_path, mouth_right):
    """The body's colour comes from its outline, so a mouth bigger than the rest of the face is still the hole."""
    from PIL import Image, ImageDraw

    path = tmp_path / "avatar.png"
    img = Image.new("RGBA", (300, 300), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)
    draw.ellipse((30, 30, 270, 270), fill=(255, 255, 255, 255))
    draw.ellipse((75, 60, 105, 90), fill=(0, 0, 0, 255))
    draw.ellipse((195, 60, 225, 90), fill=(0, 0, 0, 255))
    draw.ellipse((65, 100, mouth_right, 265), fill=(0, 0, 0, 255))
    img.save(path)
    face = profile_faces.from_picture(path)
    for size in (64, 192):
        assert _ink_at(face, size, 45 / 300, 150 / 300), f"{size} px: the cheek is ink"
        assert _ink_at(face, size, 150 / 300, 45 / 300), f"{size} px: the forehead is ink"
        assert not _ink_at(face, size, 150 / 300, 190 / 300), f"{size} px: the mouth is a hole"


def _ink_share(face: bytes, size: int) -> float:
    """The share of the idle frame at ``size`` px that is ink."""
    offset = sum(3 * s * s // 8 for s in profile_faces.SIZES if s < size)
    return sum(bin(b).count("1") for b in face[offset:offset + size * size // 8]) / (size * size)


@pytest.mark.parametrize("colour, scale", [
    ((255, 255, 255), 1), ((0, 0, 0), 1), ((128, 128, 128), 1), ((245, 230, 30), 1), ((128, 128, 128), 4)],
    ids=["white", "black", "grey", "yellow", "grey-antialiased"])
def test_a_solid_drawing_on_a_transparent_background_keeps_its_shape(tmp_path, colour, scale):
    """Its visible pixels are the shape, whatever their colour: one colour gives no light or dark parts."""
    from PIL import Image, ImageDraw

    path = tmp_path / "avatar.png"
    img = Image.new("RGBA", (300 * scale, 300 * scale), (0, 0, 0, 0))
    ImageDraw.Draw(img).ellipse((50 * scale, 40 * scale, 250 * scale, 260 * scale), fill=colour + (255,))
    if scale > 1:
        img = img.resize((300, 300), Image.Resampling.LANCZOS)
    img.save(path)
    face = profile_faces.from_picture(path)
    for size in (64, 192):
        assert 0.3 < _ink_share(face, size) < 0.7, f"{size} px: {_ink_share(face, size):.0%} ink, not the disc"


def test_a_flat_star_on_a_transparent_background_keeps_its_shape(tmp_path):
    import math

    from PIL import Image, ImageDraw

    path = tmp_path / "avatar.png"
    points = [(150 + (120 if i % 2 == 0 else 50) * math.sin(i * math.pi / 5),
               150 - (120 if i % 2 == 0 else 50) * math.cos(i * math.pi / 5)) for i in range(10)]
    img = Image.new("RGBA", (300, 300), (0, 0, 0, 0))
    ImageDraw.Draw(img).polygon(points, fill=(128, 128, 128, 255))
    img.save(path)
    face = profile_faces.from_picture(path)
    for size in (64, 192):
        assert _ink_share(face, size) > 0.15 and _ink_at(face, size, 0.5, 0.5), f"{size} px: not the star"


def test_a_profile_shows_its_face_file_then_its_avatar_then_the_mascot(tmp_path, caplog):
    home = tmp_path / "ops"
    (home / "assets").mkdir(parents=True)
    assert profile_faces.for_profile(home) is None  # nothing: the mascot

    avatar = _disc(home / "assets" / "avatar.png", (240, 240, 240), (10, 10, 10))
    converted = profile_faces.for_profile(home)
    assert converted.load() == profile_faces.from_picture(avatar)
    assert profile_faces.for_profile(home, convert=False) is None  # no Pillow: face files only

    (home / profile_faces.FACE_FILE).write_bytes(b"not a face")
    assert profile_faces.for_profile(home).hash == converted.hash  # a broken file is passed over, and said so
    assert "not a face file" in caplog.text

    assert cli.main(["face", "--out", str(home / profile_faces.FACE_FILE), "--preview", str(tmp_path / "p.png")]) == 0
    made = (home / profile_faces.FACE_FILE).read_bytes()
    hand_made = profile_faces.for_profile(home)
    assert hand_made.load() == made and hand_made.hash == profile_faces.ProfileFace.of(made).hash != converted.hash
    assert profile_faces.for_profile(home, convert=False).load() == made


def test_outside_a_checkout_the_command_says_where_to_run_it(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(face, "MASTER", tmp_path / "missing.png")
    assert cli.main(["face", "--out", str(tmp_path / "x.cpp")]) == 1
    assert "runs from a checkout of the SDK" in capsys.readouterr().err
    assert not (tmp_path / "x.cpp").exists()


def test_the_command_takes_a_picture_and_writes_a_face(tmp_path):
    Image = pytest.importorskip("PIL.Image")
    src = tmp_path / "face.png"
    img = Image.new("RGB", (256, 256), (0, 0, 0))
    for x in range(60, 200):
        for y in range(40, 220):
            img.putpixel((x, y), (255, 255, 255))
    img.save(src)

    out = tmp_path / "face.cpp"
    code = cli.main(["face", str(src), "--mask", "bright", "--out", str(out),
                     "--preview", str(tmp_path / "p.png"), "--check", str(tmp_path / "c.png")])
    assert code == 0
    text = out.read_text()
    assert "const Bitmap kBitmaps[]" in text
    assert len(arrays(text)) == 12
    assert (tmp_path / "c.png").exists(), "the geometry check is how features get placed"


def test_the_command_wants_both_eyes_or_neither(tmp_path):
    Image = pytest.importorskip("PIL.Image")
    src = tmp_path / "face.png"
    Image.new("RGB", (128, 128), (0, 0, 0)).save(src)

    with pytest.raises(SystemExit) as exc:
        cli.main(["face", str(src), "--mask", "bright", "--eye-left", "0.3", "0.4", "0.1", "0.1",
                  "--out", str(tmp_path / "x.cpp")])
    assert "both" in str(exc.value)


# -- placing the features by hand ------------------------------------------------------------------------

def parse_flags(line: str) -> dict:
    """Split a flag line back into its parts, so a test can read the numbers."""
    out, tokens, i = {}, line.split(), 0
    scalar = ("--mask", "--mouth-x", "--mouth-y", "--mouth-w", "--mouth-h")
    while i < len(tokens):
        key = tokens[i]
        if key in scalar:
            out[key] = tokens[i + 1]
            i += 2
        elif key.startswith("--"):
            values, j = [], i + 1
            while j < len(tokens) and not tokens[j].startswith("--"):
                values.append(tokens[j])
                j += 1
            out[key] = values
            i = j
        else:
            i += 1
    return out


def mascot_picker():
    """A picker over the mascot's own measurement, which the clicks are checked against."""
    master = face.load_master(MASTER)
    alpha = master.getchannel("A")
    opts = face.Options(
        eye_left=(0.2197, 0.4602, 0.0482, 0.0746), eye_right=(0.3826, 0.4349, 0.1404, 0.0835),
        mouth_x=0.2562, mouth_y=0.6133, mouth_w=0.0493, mouth_h=0.0258)
    geo = face.measure(alpha, opts)
    return face.Picker(face.ink_box(alpha), geo), geo


def test_clicking_the_mascots_features_gives_back_its_own_numbers():
    """The round trip that makes the picker trustworthy: click her art, get her flags.

    These are the coordinates the shipped frames were generated from, so a picker
    that reproduces them can be trusted on a picture nobody has measured.
    """
    picker, geo = mascot_picker()
    for name in ("left", "right"):
        x0, y0, x1, y1 = geo[name]
        picker.click((x0 + x1) / 2, (y0 + y1) / 2)
    x0, y0, x1, y1 = geo["mouth"]
    picker.click((x0 + x1) / 2, (y0 + y1) / 2)

    flags = parse_flags(picker.flags())
    assert flags["--mask"] == "alpha"
    assert abs(float(flags["--eye-left"][0]) - 0.2197) < 0.003
    assert abs(float(flags["--eye-left"][1]) - 0.4602) < 0.003
    assert abs(float(flags["--eye-left"][2]) - 0.0482) < 0.003
    assert abs(float(flags["--eye-right"][0]) - 0.3826) < 0.003
    assert abs(float(flags["--eye-right"][2]) - 0.1404) < 0.003
    assert abs(float(flags["--mouth-x"]) - 0.2562) < 0.003
    assert abs(float(flags["--mouth-y"]) - 0.6133) < 0.003


def test_a_click_moves_the_mark_and_keeps_its_size():
    """The click gives a position; the size stays what the measurement found."""
    picker, geo = mascot_picker()
    picker.click(300, 300)   # the near eye, deliberately nowhere near the art
    picker.click(700, 300)
    picker.click(400, 700)

    marks = picker.marks()
    for name, click in (("left", 300), ("right", 700)):
        x0, y0, x1, y1 = marks[name]
        assert abs((x0 + x1) / 2 - click) <= 1, name
        assert (x1 - x0, y1 - y0) == (geo[name][2] - geo[name][0],
                                      geo[name][3] - geo[name][1]), name
    x0, y0, x1, y1 = marks["mouth"]
    assert abs((x0 + x1) / 2 - 400) <= 1 and abs((y0 + y1) / 2 - 700) <= 1


def test_the_picker_waits_for_all_three_features():
    picker, _ = mascot_picker()
    assert picker.flags() is None
    picker.click(200, 400)
    picker.click(400, 400)
    assert picker.flags() is None, "the mouth is still missing"
    picker.click(300, 600)
    assert picker.flags() is not None
    assert "eye-left" in picker.prompt().lower() or picker.next_step() in ("ear_cup", "think_dot")


def test_return_skips_only_the_optional_anchors():
    picker, _ = mascot_picker()
    assert picker.skip() is False, "a required step cannot be skipped"
    picker.click(200, 400)   # near eye
    picker.click(400, 400)   # far eye
    picker.click(300, 600)   # mouth
    assert picker.next_step() == "ear_cup"
    assert picker.skip() is True, "the ear cup can be left to the geometry"
    assert picker.skip() is True, "and so can the think dot"
    assert picker.next_step() is None
    flags = parse_flags(picker.flags())
    assert flags["--ear-cup"] == ["0.6200", "0.3000"]
    assert flags["--think-dot"] == ["0.8200", "0.1100"]


def test_a_picked_anchor_overrides_the_default():
    picker, _ = mascot_picker()
    picker.click(200, 400)
    picker.click(400, 400)
    picker.click(300, 600)
    picker.click(700, 200)   # where the waves should start on this art
    flags = parse_flags(picker.flags())
    assert flags["--ear-cup"] == ["0.7181", "0.1809"]
    assert flags["--think-dot"] == ["0.8200", "0.1100"]


@pytest.mark.parametrize("plain", [False, True])
def test_picker_command_runs_in_the_shell_and_preserves_the_picture(tmp_path, plain):
    from PIL import Image, ImageDraw

    src = tmp_path / "artist's $face.png"
    art = Image.new("RGB", (1200, 1200), (150, 150, 150))
    ImageDraw.Draw(art).rectangle((192, 192, 703, 831), fill="white")
    art.save(src)
    opts = face.Options(mask="bright", threshold=200, crop=(64, 64, 1088, 1088),
                        blink="dark", plain=plain, eye_left=(.25, .3, .125, .1),
                        eye_right=(.75, .3, .125, .1), eye_grow=2, mouth_grow=2,
                        mouth_w=.125, mouth_h=.1, ear_cup=(.25, .25), think_dot=(.75, .125))
    master = face.load_master(src, mask=opts.mask, threshold=opts.threshold, crop=opts.crop)
    alpha = master.getchannel("A")
    picker = face.Picker(face.ink_box(alpha, opts.threshold), face.measure(alpha, opts), opts)
    for x, y in ((256, 320), (512, 320), (384, 576)):
        picker.click(x, y)
    picker.skip()
    picker.skip()

    command = picker.command(src) + " --out face.cpp --preview preview.png --check check.png"
    # Keep the parent's PYTHONPATH: it may be what makes hermes_gadget_plugin importable.
    pythonpath = filter(None, [str(REPO / "python"), os.environ.get("PYTHONPATH")])
    env = dict(os.environ, PYTHONPATH=os.pathsep.join(pythonpath))
    env["PATH"] = str(Path(sys.executable).parent) + os.pathsep + env["PATH"]
    shell = (["powershell", "-NoProfile", "-NonInteractive", "-Command", command]
             if os.name == "nt" else ["/bin/sh", "-c", command])
    # The command is non-interactive, so do not inherit stdin: on Windows the parent's
    # STD_INPUT_HANDLE is stale once pytest's fd capture has replaced fd 0, and spawning
    # with it fails with "WinError 6: The handle is invalid".
    result = subprocess.run(shell, cwd=tmp_path, env=env, stdin=subprocess.DEVNULL,
                            capture_output=True, text=True, timeout=60, check=False)
    assert result.returncode == 0, result.stdout + result.stderr
    assert "ink box:   x 128..640  y 128..768" in result.stdout
    assert "eyes:      left (192, 256, 320, 384)  right (448, 256, 576, 384)" in result.stdout
    assert "mouth:     (320, 512, 448, 640)" in result.stdout
    assert "ear cup:   (256, 288)   think dot: (512, 208)" in result.stdout
    data = arrays((tmp_path / "face.cpp").read_text())
    assert len(data) == 12
    assert (data["kIdle192"] == data["kBlink192"]) is plain
    assert (data["kIdle192"] == data["kTalk192"]) is plain
    assert Image.open(tmp_path / "check.png").size == (512, 704)


def test_picked_mascot_positions_are_used_by_the_command(tmp_path, capsys):
    picker, _ = mascot_picker()
    for x, y in ((300, 300), (700, 300), (400, 700)):
        picker.click(x, y)
    assert cli.main(["face", str(MASTER), *shlex.split(picker.flags()),
                     "--out", str(tmp_path / "face.cpp"), "--preview", str(tmp_path / "p.png"),
                     "--check", str(tmp_path / "c.png")]) == 0
    assert "mouth:     (377, 687, 423, 713)" in capsys.readouterr().out
    assert (tmp_path / "face.cpp").read_text() != SHIPPED.read_text()


def test_pick_without_a_picture_is_refused(capsys):
    assert cli.main(["face", "--pick"]) == 1
    assert "--pick needs a picture" in capsys.readouterr().err


def test_the_picker_says_what_it_needs_when_there_is_no_tk(tmp_path, monkeypatch):
    """The venv on the machine this was written on has no _tkinter; the message must say so."""
    import sys
    Image = pytest.importorskip("PIL.Image")
    src = tmp_path / "face.png"
    Image.new("RGB", (128, 128), (0, 0, 0)).save(src)
    monkeypatch.setitem(sys.modules, "tkinter", None)  # None in sys.modules halts the import

    with pytest.raises(SystemExit) as exc:
        face.pick_features(src, face.Options(mask="bright"))
    assert "Tk" in str(exc.value) and "brew install python-tk" in str(exc.value)


def _badge(path: Path, transparent: bool) -> Path:
    """An original drawing: a rose disc with a black eye, on transparency or on a sky-blue square."""
    from PIL import Image, ImageDraw

    img = Image.new("RGBA", (400, 300), (0, 0, 0, 0) if transparent else (90, 170, 240, 255))
    draw = ImageDraw.Draw(img)
    draw.ellipse((100, 50, 300, 250), fill=(220, 60, 120, 255))
    draw.ellipse((160, 120, 190, 150), fill=(0, 0, 0, 255))
    img.save(path)
    return path


def _px(face, x: int, y: int) -> int:
    i = 2 * (y * face.px + x)
    return face.rgb565[i] | face.rgb565[i + 1] << 8


def test_a_colour_avatar_keeps_its_shape_on_transparency_and_is_cropped_when_opaque(tmp_path):
    rose = (220 & 0xF8) << 8 | (60 & 0xFC) << 3 | 120 >> 3
    shape = profile_faces.colour_from_picture(_badge(tmp_path / "t.png", True), 144)
    assert shape.px == 144 and len(shape.rgb565) == 144 * 144 * 2
    assert _px(shape, 0, 0) == 0 and _px(shape, 143, 143) == 0  # transparent corners: the screen shows through
    assert _px(shape, 72, 72) == rose
    # The whole disc is in the square: its 400x300 canvas is fitted, not cropped (the disc spans 72 px of 144).
    row = [_px(shape, x, 80) for x in range(144)]
    assert row.count(rose) > 60 and row[0] == row[143] == 0
    assert _px(shape, 63, 66) == 0x0020  # the black eye stays black, not transparent

    opaque = profile_faces.colour_from_picture(_badge(tmp_path / "o.png", False), 144)
    sky = (90 & 0xF8) << 8 | (170 & 0xFC) << 3 | 240 >> 3
    assert _px(opaque, 0, 0) == sky  # cropped to the square, background and all
    assert 0 not in {_px(opaque, x, y) for x in range(144) for y in range(144)}
    assert all(0 <= v <= 1000 for v in opaque.anchors) and len(opaque.anchors) == 10


def test_a_colour_face_is_named_by_its_picture_and_its_size_and_a_face_file_still_wins(tmp_path):
    home = tmp_path / "ops"
    (home / "assets").mkdir(parents=True)
    _badge(home / "assets" / "avatar.png", True)
    one_colour = profile_faces.for_profile(home)
    colour = profile_faces.for_profile(home, colour_px=144)
    assert isinstance(colour.load(), profile_faces.ColourFace) and colour.load().px == 144
    assert len({one_colour.hash, colour.hash, profile_faces.for_profile(home, colour_px=192).hash}) == 3
    assert profile_faces.for_profile(home, colour_px=144).hash == colour.hash  # a reconnect finds it again
    assert profile_faces.for_profile(home, convert=False, colour_px=144) is None  # no Pillow: face files only

    assert cli.main(["face", "--out", str(home / profile_faces.FACE_FILE), "--preview", str(tmp_path / "p.png")]) == 0
    made = (home / profile_faces.FACE_FILE).read_bytes()
    assert profile_faces.for_profile(home, colour_px=144).load() == made


def _moving_face(path: Path, eyes=(100, 120), mouth=(200, 206), shift: int = 0) -> Path:
    """An original picture: a rose disc on sky blue with black eyes and mouth across the rows given (of
    300), or none where None. `shift` moves all of it down."""
    from PIL import Image, ImageDraw

    img = Image.new("RGB", (400, 300), (90, 170, 240))
    draw = ImageDraw.Draw(img)
    draw.ellipse((100, 30 + shift, 300, 270 + shift), fill=(220, 60, 120))
    for rows, x0, x1 in ((eyes, 150, 250), (mouth, 170, 230)):
        if rows:
            draw.rectangle((x0, rows[0] + shift, x1, rows[1] + shift), fill=(0, 0, 0))
    img.save(path)
    return path


def _frames_home(tmp_path: Path, avatar: str = "avatar.png", **frames) -> Path:
    """A profile whose avatar is _moving_face(), with `blink`/`talk` pictures as _moving_face keywords:
    `blink={"eyes": None}` saves avatar-blink.png with the eyes gone. A `name` key sets the file name."""
    home = tmp_path / avatar
    (home / "assets").mkdir(parents=True)
    _moving_face(home / "assets" / avatar)
    for frame, kw in frames.items():
        kw = dict(kw)
        _moving_face(home / "assets" / kw.pop("name", f"avatar-{frame}.png"), **kw)
    return home


def _rows(face, data: bytes, y0: int, y1: int) -> bytes:
    return data[y0 * 2 * face.px: y1 * 2 * face.px]


def _most(a: bytes, b: bytes) -> int:
    """The largest difference between two runs of RGB565 pixels, in levels of 255; 255 where one is
    transparent and the other not."""
    most = 0
    for (p,), (q,) in zip(struct.iter_unpack("<H", a), struct.iter_unpack("<H", b)):
        most = max(most, 255 if (not p) != (not q) else max(abs((p >> 11) - (q >> 11)) * 8,
                                                             abs((p >> 5 & 63) - (q >> 5 & 63)) * 4,
                                                             abs((p & 31) - (q & 31)) * 8))
    return most


def test_blink_and_talk_pictures_send_only_the_rows_they_change(tmp_path):
    home = _frames_home(tmp_path, blink={"eyes": None}, talk={"mouth": (195, 235)})
    face = profile_faces.for_profile(home, colour_px=144, frames=True).load()
    still = profile_faces.colour_from_picture(home / "assets" / "avatar.png", 144)
    assert face.rgb565 == still.rgb565 and face.anchors == still.anchors
    for name, band in (("avatar-blink.png", face.blink), ("avatar-talk.png", face.talk)):
        whole = profile_faces.colour_from_picture(home / "assets" / name, 144).rgb565
        y, n, pixels = band
        assert 0 < n and y + n <= 144 and pixels == _rows(face, whole, y, y + n)
        # The band is exactly the rows that change by more than 16 levels: its first and last rows do, and
        # outside it nothing does.
        assert _most(_rows(face, whole, y, y + 1), _rows(face, still.rgb565, y, y + 1)) > 16
        assert _most(_rows(face, whole, y + n - 1, y + n), _rows(face, still.rgb565, y + n - 1, y + n)) > 16
        assert _most(_rows(face, whole, 0, y), _rows(face, still.rgb565, 0, y)) <= 16
        assert _most(_rows(face, whole, y + n, 144), _rows(face, still.rgb565, y + n, 144)) <= 16
    assert face.blink[0] < face.talk[0]  # the eyes are above the mouth
    assert face.blink[1] + face.talk[1] <= 144 // 2

    # A device without frames gets the still face, named as before; the pictures name a face that moves.
    plain = profile_faces.for_profile(home, colour_px=144)
    assert plain.load().blink is None and plain.load().talk is None
    moving = profile_faces.for_profile(home, colour_px=144, frames=True).hash
    for name in ("avatar-blink.png", "avatar-talk.png"):
        (home / "assets" / name).unlink()
    assert profile_faces.for_profile(home, colour_px=144, frames=True).hash == plain.hash != moving


def test_either_frame_alone_moves_and_the_other_stays_still(tmp_path):
    # JPEG and WebP too: saved like the avatar, the rows they leave alone come out the same.
    home = _frames_home(tmp_path, "avatar.jpg", talk={"mouth": (195, 235), "name": "avatar-talk.jpg"})
    face = profile_faces.for_profile(home, colour_px=144, frames=True).load()
    assert face.blink is None and face.talk is not None
    home = _frames_home(tmp_path, "avatar.webp", blink={"eyes": None, "name": "avatar-blink.webp"})
    face = profile_faces.for_profile(home, colour_px=144, frames=True).load()
    assert face.blink is not None and face.talk is None


def test_a_frame_that_changes_too_many_rows_leaves_the_face_still_and_is_said_once(tmp_path, caplog, monkeypatch):
    monkeypatch.setattr(profile_faces, "_refused", set())
    home = _frames_home(tmp_path, blink={"eyes": None, "shift": 40}, talk={"mouth": (195, 235)})
    found = profile_faces.for_profile(home, colour_px=144, frames=True)
    with caplog.at_level("WARNING", logger="hermes_gadget_plugin.face"):
        face = found.load()
        assert face.blink is None and face.talk is None  # the talk picture fits, but the face stays still
        assert face.rgb565 == profile_faces.colour_from_picture(home / "assets" / "avatar.png", 144).rgb565
        found.load()  # a reconnect makes it again: the log does not repeat
    refusals = [r.getMessage() for r in caplog.records if "avatar-blink.png" in r.getMessage()]
    assert len(refusals) == 1
    blink = re.escape(str(home / "assets" / "avatar-blink.png"))
    assert re.fullmatch(blink + r" differs from avatar\.png in \d+ of 144 rows, more than the 72 the device has "
                        r"room for; draw it from the same picture with only the eyes changed", refusals[0]), refusals[0]


def test_bands_that_do_not_fit_together_leave_the_face_still(tmp_path, caplog, monkeypatch):
    monkeypatch.setattr(profile_faces, "_refused", set())
    # Each fits alone in 72 rows; together they need more.
    home = _frames_home(tmp_path, blink={"eyes": (40, 150)}, talk={"mouth": (180, 270)})
    with caplog.at_level("WARNING", logger="hermes_gadget_plugin.face"):
        face = profile_faces.for_profile(home, colour_px=144, frames=True).load()
    assert face.blink is None and face.talk is None
    assert re.search(re.escape(str(home / "assets" / "avatar-blink.png")) + " and " +
                     re.escape(str(home / "assets" / "avatar-talk.png")) +
                     r" differ from avatar\.png in \d+ rows together, more than the 72 the device has room for",
                     caplog.text), caplog.text
    (home / "assets" / "avatar-blink.png").unlink()
    assert profile_faces.for_profile(home, colour_px=144, frames=True).load().talk is not None


def test_each_profiles_refused_frame_is_said_with_its_path(tmp_path, caplog, monkeypatch):
    monkeypatch.setattr(profile_faces, "_refused", set())
    homes = [_frames_home(tmp_path / name, blink={"eyes": None, "shift": 40}) for name in ("ops", "default")]
    with caplog.at_level("WARNING", logger="hermes_gadget_plugin.face"):
        for home in homes:
            assert profile_faces.for_profile(home, colour_px=144, frames=True).load().blink is None
    for home in homes:  # the same picture in two profiles: two files to fix
        assert caplog.text.count(str(home / "assets" / "avatar-blink.png") + " differs") == 1


def test_a_frame_file_that_is_no_picture_leaves_the_still_avatar(tmp_path, caplog, monkeypatch):
    monkeypatch.setattr(profile_faces, "_refused", set())
    home = _frames_home(tmp_path, talk={"mouth": (195, 235)})
    (home / "assets" / "avatar-blink.png").write_bytes(b"not a png")
    found = profile_faces.for_profile(home, colour_px=144, frames=True)
    with caplog.at_level("WARNING", logger="hermes_gadget_plugin.face"):
        face = found.load()
        found.load()
    assert face.blink is None and face.talk is None
    assert face.rgb565 == profile_faces.colour_from_picture(home / "assets" / "avatar.png", 144).rgb565
    assert caplog.text.count(str(home / "assets" / "avatar-blink.png") + " is not a picture") == 1


def test_a_frame_that_turns_black_into_transparency_changes_those_rows(tmp_path):
    """Black is one green step from transparent in RGB565, well inside the noise allowed; it still counts."""
    from PIL import Image, ImageDraw

    home = tmp_path / "ops"
    (home / "assets").mkdir(parents=True)
    for name, eye in (("avatar.png", (0, 0, 0, 255)), ("avatar-blink.png", (0, 0, 0, 0))):
        img = Image.new("RGBA", (144, 144), (0, 0, 0, 0))  # drawn at the device's size: nothing is resampled
        draw = ImageDraw.Draw(img)
        draw.rectangle((24, 24, 119, 119), fill=(220, 60, 120, 255))
        draw.rectangle((48, 50, 95, 59), fill=eye)
        img.save(home / "assets" / name)
    face = profile_faces.for_profile(home, colour_px=144, frames=True).load()
    assert face.blink is not None and face.blink[:2] == (50, 10)


@pytest.mark.parametrize("channel", [1, 2], ids=["green", "blue"])
def test_a_change_in_one_colour_counts_past_16_levels(tmp_path, channel):
    """Rows 50-59 change 40 levels in green or blue only, rows 80-89 by 12: a band of rows 50-59."""
    from PIL import Image, ImageDraw

    home = tmp_path / "ops"
    (home / "assets").mkdir(parents=True)
    grey = (120, 120, 120)
    Image.new("RGB", (144, 144), grey).save(home / "assets" / "avatar.png")  # at the device's size: no resampling
    frame = Image.new("RGB", (144, 144), grey)
    draw = ImageDraw.Draw(frame)
    for (top, bottom), step in (((50, 59), 40), ((80, 89), 12)):
        draw.rectangle((0, top, 143, bottom), fill=tuple(v + step * (i == channel) for i, v in enumerate(grey)))
    frame.save(home / "assets" / "avatar-blink.png")
    blink = profile_faces.for_profile(home, colour_px=144, frames=True).load().blink
    assert blink is not None and blink[:2] == (50, 10)


def _sent_faces(tmp_path: Path, home: Path, change=None) -> list:
    """What a paired colour device with frames is sent for `home`'s face: once, and once more after
    `change()` when given."""
    import asyncio

    from hermes_gadget_plugin.hub import DeviceHub, DeviceSession, HubDelegate
    from hermes_gadget_plugin.store import DeviceStore
    from test_plugin_units import _MediaWire

    class Profile(HubDelegate):
        async def face(self, session):
            return profile_faces.for_profile(home, colour_px=144, frames=True)

    async def run():
        wire = _MediaWire()
        hub = DeviceHub(DeviceStore(tmp_path / "store"), Profile())
        session = DeviceSession(hub, wire, {"device_id": "hg-1", "caps": {"faces": {"v": 2, "px": 144, "frames": True}}})
        session.paired = True
        hub.sessions[session.device_id] = session
        await session.update_face()
        if change:
            change()
            await session.update_face()
        return wire.sent

    return asyncio.run(run())


def test_a_frame_file_that_is_no_picture_sends_the_avatar_alone(tmp_path):
    from hermes_gadget_plugin.protocol import parse_binary

    home = _frames_home(tmp_path, talk={"mouth": (195, 235)})
    (home / "assets" / "avatar-blink.png").write_bytes(b"not a png")
    still = profile_faces.colour_from_picture(home / "assets" / "avatar.png", 144)
    start, *chunks, end = _sent_faces(tmp_path, home)
    assert start["type"] == "face.start" and "blink" not in start and "talk" not in start
    assert start["anchors"] == list(still.anchors)
    assert b"".join(parse_binary(chunk).payload for chunk in chunks) == still.rgb565
    assert end == {"type": "face.end", "stream": start["stream"]}


def test_removing_an_empty_frame_file_lets_the_other_frame_move(tmp_path):
    """An empty blink file leaves the face still; once it goes, the talk picture moves the mouth."""
    home = _frames_home(tmp_path, talk={"mouth": (195, 235)})
    blink = home / "assets" / "avatar-blink.png"
    blink.write_bytes(b"")
    starts = [m for m in _sent_faces(tmp_path, home, blink.unlink)
              if isinstance(m, dict) and m["type"] == "face.start"]
    assert len(starts) == 2 and "talk" not in starts[0] and "talk" in starts[1]


def test_a_frame_with_transparent_eyes_is_cropped_like_its_opaque_avatar(tmp_path):
    """A 400x300 opaque avatar is cropped to the square; a blink picture that cuts its eyes out to
    transparency is not fitted whole for that, so only the eye rows change."""
    from PIL import Image, ImageDraw

    home = _frames_home(tmp_path)
    blink = Image.open(home / "assets" / "avatar.png").convert("RGBA")
    ImageDraw.Draw(blink).rectangle((150, 100, 250, 120), fill=(0, 0, 0, 0))
    blink.save(home / "assets" / "avatar-blink.png")
    face = profile_faces.for_profile(home, colour_px=144, frames=True).load()
    assert face.blink is not None
    y, rows, _ = face.blink
    assert 40 <= y and y + rows <= 66  # the eyes, rows 100-120 of 300, are rows 48-58 of 144


def test_a_profile_thumbnail_is_its_avatar_in_colour_or_its_face_files_idle_frame(tmp_path):
    home = tmp_path / "ops"
    (home / "assets").mkdir(parents=True)
    assert profile_faces.thumb_for_profile(home, px=96) is None  # nothing to show: the initial
    _badge(home / "assets" / "avatar.png", True)
    thumb = profile_faces.thumb_for_profile(home, px=96)
    data = thumb.load()
    assert len(data) == 96 * 96 * 2
    rose = (220 & 0xF8) << 8 | (60 & 0xFC) << 3 | 120 >> 3
    pixels = [p for (p,) in struct.iter_unpack("<H", data)]
    assert pixels[0] == 0  # the transparent corner stays transparent
    assert pixels.count(rose) > 1000  # the rose disc, in colour
    # Named by its picture and size, apart from the profile's own face of the same picture.
    assert profile_faces.thumb_for_profile(home, px=96).hash == thumb.hash
    assert len({thumb.hash, profile_faces.thumb_for_profile(home, px=64).hash,
                profile_faces.for_profile(home, colour_px=96).hash}) == 3
    assert profile_faces.thumb_for_profile(home, convert=False, px=96) is None  # no Pillow: face files only

    # A face file wins, as it does for the profile's face: its idle frame in the one-colour face's ink.
    assert cli.main(["face", "--out", str(home / profile_faces.FACE_FILE), "--preview", str(tmp_path / "p.png")]) == 0
    from_file = profile_faces.thumb_for_profile(home, convert=False, px=96)
    assert from_file is not None and from_file.hash != thumb.hash
    ink = set(p for (p,) in struct.iter_unpack("<H", from_file.load()))
    r, g, b = profile_faces.THUMB_INK
    assert ink == {0, (r & 0xF8) << 8 | (g & 0xFC) << 3 | b >> 3}
    (home / profile_faces.FACE_FILE).write_bytes(b"not a face")  # a broken face file: the avatar again
    assert profile_faces.thumb_for_profile(home, px=96).hash == thumb.hash


def test_pictures_open_only_in_the_formats_named_so_jpeg_2000_never_reaches_pillow(tmp_path):
    """GHSA-78g4-xqwv-q3g8: the OpenJPEG that Pillow wheels bundle can overflow on a crafted JPEG 2000
    file. Avatars, agent images and the face command name the formats they read, so a .jp2 renamed to
    avatar.png is refused before any decoder sees it, on every Pillow version."""
    Image = pytest.importorskip("PIL.Image")
    from hermes_gadget_plugin import imaging

    from PIL import features

    # The save handler is registered even when Pillow was built without OpenJPEG; the codec is what counts.
    if not features.check("jpg_2000"):
        pytest.skip("this Pillow cannot write JPEG 2000")
    jp2 = tmp_path / "avatar.png"
    Image.new("RGB", (32, 32), (200, 40, 40)).save(jp2, format="JPEG2000")
    assert Image.open(jp2).format == "JPEG2000"  # Pillow itself would decode it
    for read in (lambda: imaging.to_rgb565(jp2, 64, 64), lambda: profile_faces.from_picture(jp2),
                 lambda: profile_faces.crops(jp2), lambda: face.load_master(jp2, mask="bright")):
        with pytest.raises(Image.UnidentifiedImageError):
            read()
    png = tmp_path / "ok.png"
    Image.new("RGB", (32, 32), (200, 40, 40)).save(png)
    assert imaging.to_rgb565(png, 16, 16).width == 16  # the formats named still open
