#!/usr/bin/env python3
"""Turn ESP-IDF builds into release files: one image per board, its app, checksums and a manifest.

For each board it writes:

    hermes-gadget-<board>-<version>.bin      bootloader, partition table, OTA data and app, from
                                             address 0. Flashed at 0x0 it also erases the
                                             device's settings, so the device pairs again.
    hermes-gadget-<board>-<version>-app.bin  the app alone, for `hermes gadget update`.

plus SHA256SUMS and manifest.json, which describes each build for the browser installer: the
chip, flash size and PSRAM it needs, and the settings area to leave alone so a reinstalled
device keeps its Wi-Fi, server and key.

    python tools/package_release.py --all --out dist
    python tools/package_release.py --board esp32s3-breadboard --out dist --expect-version 0.1.0

Run tools/build_board.py first. The packager reads build/<profile>/flasher_args.json
and sdkconfig, or the same files staged together with tools/stage_idf_build.py.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import struct
import sys
import zipfile
from dataclasses import dataclass
from pathlib import Path

from board_profiles import PROJECT_DIR, board_selection, profiles, sdkconfig_values
from check_size import TYPE_APP, partitions

PROJECT_NAME = "hermes_gadget"      # esp_app_desc_t.project_name of every Hermes Gadget image
BOARD_TAG = b"HGBOARD="             # the board name the firmware reports (main/board.cpp)
INSTALLER_URL = "https://adolanium.github.io/hermes-gadget-sdk/"
GIT_URL = "https://github.com/Adolanium/hermes-gadget-sdk.git"
TYPE_DATA, SUBTYPE_OTA, SUBTYPE_NVS = 0x01, 0x00, 0x02
# Where the second-stage bootloader goes (ESP-IDF's ESP_ROM_BOOTLOADER_OFFSET_FLASH); the
# other chips after the ESP32-S2 start at 0.
BOOTLOADER_OFFSET = {"esp32": 0x1000, "esp32s2": 0x1000, "esp32p4": 0x2000, "esp32s31": 0x2000}
CHIP_NAMES = {"esp32": "ESP32", "esp32s2": "ESP32-S2", "esp32s3": "ESP32-S3", "esp32c3": "ESP32-C3",
              "esp32c6": "ESP32-C6", "esp32h2": "ESP32-H2", "esp32p4": "ESP32-P4", "esp32s31": "ESP32-S31"}
# Published installer IDs are stable even when the source profile has a different name.
RELEASE_IDS = {
    "crowpanel-5.0": "crowpanel-5",
    "esp32s3-knob-touch-lcd-1.8": "esp32s3-knob-touch-lcd-18",
    "spotpear-esp32-s3-1.28-box": "spotpear-box128",
    "spotpear-esp32-s3-1.54-muma": "spotpear-muma",
    "waveshare-esp32-s3-touch-amoled-1.32": "waveshare-touch-amoled-132",
    "waveshare-esp32-s3-touch-amoled-1.43c": "waveshare-touch-amoled-143c",
    "waveshare-esp32-s3-touch-lcd-1.83": "waveshare-touch-lcd-183",
    "waveshare-esp32-s3-touch-lcd-1.85c-v2": "esp32s3-touch-lcd-185c-v2",
    "waveshare-esp32s3-lcd-154": "esp32s3-lcd-154",
}
FLASH_ENTRIES = ("bootloader", "partition-table", "otadata", "app")
ELF_SHA256_OFFSET = 0xB0  # app_elf_sha256 in the image's esp_app_desc_t
# Partitions a vendor filled at the factory and nothing can restore (the SenseCAP Watcher's
# per-device `nvsfactory`). The installer writes around them; the full image, written whole, erases them.
FACTORY_LABELS = ("nvsfactory",)


class PackageError(Exception):
    pass


@dataclass
class Build:
    board: str          # the published installer ID
    image: bytes
    app: bytes
    version: str
    image_board: str    # the board name inside the image, which the device reports to Hermes
    chip: str
    flash_size: str
    psram: str | None   # "hex", "octal", "quad" or None
    settings: tuple[int, int] | None  # the NVS partition: (offset, size)
    meta: dict
    keep: tuple[tuple[int, int], ...] = ()  # factory partitions never to write: (offset, size)


def _cstr(raw: bytes) -> str:
    return raw.split(b"\0", 1)[0].decode("utf-8", "replace")


def release_id(profile: str) -> str:
    return RELEASE_IDS.get(profile, profile)


def read_flash_files(build: Path) -> tuple[str, dict[str, tuple[int, Path]]]:
    """Read the chip, locations and paths from a native ESP-IDF build manifest."""
    manifest = build / "flasher_args.json"
    try:
        flash = json.loads(manifest.read_text(encoding="utf-8"))
        chip = flash["extra_esptool_args"]["chip"]
        parts = {}
        for name in FLASH_ENTRIES:
            entry = flash[name]
            offset = int(entry["offset"], 0)
            filename = Path(entry["file"])
            path = (build / filename).resolve()
            if filename.is_absolute() or not path.is_relative_to(build.resolve()) or offset < 0:
                raise ValueError(f"invalid path or offset for {name}")
            if entry.get("encrypted") not in (None, "false", False):
                raise ValueError(f"{name} requires flash encryption")
            parts[name] = offset, path
        actual = {int(offset, 0): (build / file).resolve() for offset, file in flash["flash_files"].items()}
        expected = {offset: path for offset, path in parts.values()}
        if len(expected) != len(parts) or actual != expected:
            raise ValueError("flash_files differs from the bootloader, partition-table, otadata and app entries")
    except FileNotFoundError:
        raise PackageError(f"{build} has no flasher_args.json; run: python tools/build_board.py {build.name}") from None
    except (AttributeError, KeyError, TypeError, ValueError) as exc:
        raise PackageError(f"{manifest}: {exc}") from exc
    return chip, parts


def app_identity(app: bytes) -> tuple[str, str]:
    """(version, board) from a Hermes Gadget app image."""
    if len(app) < 256 or app[0] != 0xE9 or struct.unpack_from("<I", app, 32)[0] != 0xABCD5432:
        raise PackageError("firmware.bin is not an ESP-IDF app image")
    project = _cstr(app[80:112])
    if project != PROJECT_NAME:
        raise PackageError(f"firmware.bin is {project!r}, not Hermes Gadget firmware")
    board = ""
    tag = app.find(BOARD_TAG)
    while tag >= 0 and not board:  # older images also hold a nameless copy of the tag
        board = _cstr(app[tag + len(BOARD_TAG): tag + len(BOARD_TAG) + 64])
        tag = app.find(BOARD_TAG, tag + 1)
    if not board:
        raise PackageError("firmware.bin carries no board name (HGBOARD=...)")
    return _cstr(app[48:80]), board


def merge(parts: list[tuple[int, bytes]]) -> bytes:
    """Place each (address, data) in one image, gaps erased (0xFF) as on blank flash."""
    image = bytearray(b"\xff" * max(offset + len(data) for offset, data in parts))
    end = 0
    for offset, data in sorted(parts):
        if offset < end:
            raise PackageError(f"image parts overlap at 0x{offset:x}")
        image[offset:offset + len(data)] = data
        end = offset + len(data)
    return bytes(image)


def verify_identity(app: bytes, profile: Path, sdk: dict[str, str]) -> tuple[str, str]:
    version, image_board = app_identity(app)
    expected_name = sdkconfig_values(profile / "sdkconfig.defaults").get("CONFIG_HG_BOARD_NAME")
    expected = expected_name or board_selection(profile)
    configured = sdk.get("CONFIG_HG_BOARD_NAME") or sdk.get("CONFIG_ESP_BOARD_NAME")
    if expected != image_board or expected != configured:
        raise PackageError(f"{profile.name}: image HGBOARD={image_board!r}, sdkconfig selects "
                           f"{configured!r}, profile expects {expected!r}")
    return version, image_board


def verify_elf(app: Path) -> Path:
    elf = app.with_suffix(".elf")
    if not elf.is_file():
        raise PackageError(f"{elf} is missing")
    with app.open("rb") as binary:
        binary.seek(ELF_SHA256_OFFSET)
        expected = binary.read(32)
    if hashlib.sha256(elf.read_bytes()).digest() != expected:
        raise PackageError(f"{elf}: ELF SHA-256 differs from the app's embedded ELF SHA-256")
    return elf


def build_for(profile: Path, build: Path) -> Build:
    target, paths = read_flash_files(build)
    sdk = sdkconfig_values(build / "sdkconfig")
    expected_target = sdkconfig_values(profile / "sdkconfig.defaults").get("CONFIG_IDF_TARGET")
    if target != expected_target or target != sdk.get("CONFIG_IDF_TARGET"):
        raise PackageError(f"{profile.name}: flasher chip {target!r}, sdkconfig target "
                           f"{sdk.get('CONFIG_IDF_TARGET')!r}, profile expects {expected_target!r}")
    offsets = {name: offset for name, (offset, _) in paths.items()}
    if offsets["bootloader"] != BOOTLOADER_OFFSET.get(target, 0):
        raise PackageError(f"{profile.name}: invalid bootloader offset {offsets['bootloader']:#x} for {target}")
    if offsets["partition-table"] != int(sdk.get("CONFIG_PARTITION_TABLE_OFFSET", "0x8000"), 0):
        raise PackageError(f"{profile.name}: partition table offset differs from sdkconfig")

    data = {name: path.read_bytes() for name, (_, path) in paths.items()}
    entries = partitions(data["partition-table"])
    app_partition = min((part for part in entries if part.type == TYPE_APP),
                        key=lambda part: part.offset, default=None)
    otadata = next((part for part in entries if part.type == TYPE_DATA and part.subtype == SUBTYPE_OTA), None)
    if not app_partition or not otadata:
        raise PackageError(f"{profile.name}: the partition table needs app and OTA data partitions")
    for name, part in (("app", app_partition), ("otadata", otadata)):
        if offsets[name] != part.offset or len(data[name]) > part.size:
            raise PackageError(f"{profile.name}: {name} flash offset or size does not match '{part.label}'")
    # The firmware uses the NVS labelled "nvs". A vendor's factory NVS can precede it.
    nvs_entries = [part for part in entries if part.type == TYPE_DATA and part.subtype == SUBTYPE_NVS]
    nvs = next((part for part in nvs_entries if part.label == "nvs"), nvs_entries[0] if nvs_entries else None)
    keep = tuple((part.offset, part.size) for part in entries if part.label in FACTORY_LABELS)
    version, image_board = verify_identity(data["app"], profile, sdk)
    meta_path = profile / "board.json"
    meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.is_file() else {}
    psram = None
    if sdk.get("CONFIG_SPIRAM") == "y":
        psram = ("hex" if sdk.get("CONFIG_SPIRAM_MODE_HEX") == "y" else
                 "octal" if sdk.get("CONFIG_SPIRAM_MODE_OCT") == "y" else "quad")
    parts = [(offset, data[name]) for name, offset in offsets.items()]
    return Build(board=release_id(profile.name), image=merge(parts), app=data["app"], version=version,
                 image_board=image_board, chip=CHIP_NAMES.get(target, target.upper()),
                 flash_size=sdk.get("CONFIG_ESPTOOLPY_FLASHSIZE", ""), psram=psram,
                 settings=(nvs.offset, nvs.size) if nvs else None, meta=meta, keep=keep)


def _file(path: Path, data: bytes) -> dict:
    path.write_bytes(data)
    return {"path": path.name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def build_notices(project: Path) -> list[tuple[Path, str]]:
    """The installed driver sources' and ESP-IDF's notices, as (file, name in the archive)."""
    roots = [(project / "managed_components", "components")]
    if idf_path := os.environ.get("IDF_PATH"):
        roots.append((Path(idf_path), "esp-idf"))
    files = []
    for root, prefix in roots:
        if not root.is_dir():
            continue
        for entry in root.rglob("*"):
            if entry.is_file() and entry.name.upper().startswith(("LICENSE", "LICENCE", "NOTICE", "COPYING", "COPYRIGHT")):
                files.append((entry, f"{prefix}/{entry.relative_to(root).as_posix()}"))
    return files


def license_archive(project: Path, path: Path, extra: list[Path] = ()) -> dict:
    """Ship notices with binary artifacts, including the installed driver sources' notices.

    Each directory in `extra` holds the notices of a build made elsewhere (an idf.py board's,
    from tools/stage_idf_build.py), added under their paths relative to it.
    """
    repo = PROJECT_DIR.parents[1]
    files = [(repo / name, name) for name in ("LICENSE", "NOTICE", "THIRD_PARTY_NOTICES.md")]
    files.extend((p, p.relative_to(repo).as_posix()) for p in (repo / "LICENSES").rglob("*") if p.is_file())
    files.extend(build_notices(project))
    for root in extra:
        files.extend((p, p.relative_to(root).as_posix()) for p in root.rglob("*") if p.is_file())
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for source, name in sorted(files, key=lambda item: item[1]):
            info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            archive.writestr(info, source.read_bytes())
    data = path.read_bytes()
    return {"path": path.name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def write_release(builds: list[Build], out: Path, project: Path = PROJECT_DIR, notices: list[Path] = ()) -> dict:
    versions = sorted({b.version for b in builds})
    if len(versions) != 1:
        raise PackageError(f"the boards report different versions: {', '.join(versions)}")
    version = versions[0]
    out.mkdir(parents=True, exist_ok=True)
    manifest = {"name": "Hermes Gadget", "version": version, "builds": []}
    manifest["licenses"] = license_archive(project, out / f"hermes-gadget-{version}-licenses.zip", notices)
    for b in builds:
        stem = f"hermes-gadget-{b.board}-{version}"
        manifest["builds"].append({
            "board": b.board,
            "image_board": b.image_board,
            "title": b.meta.get("title") or b.board,
            "summary": b.meta.get("summary", ""),
            "docs": b.meta.get("docs", ""),
            "ready_made": bool(b.meta.get("ready_made")),  # an all-in-one board: nothing to wire
            "chip": b.chip,
            "flash_size": b.flash_size,
            "psram": b.psram,
            "image": _file(out / f"{stem}.bin", b.image),
            "app": _file(out / f"{stem}-app.bin", b.app),
            "settings": {"offset": b.settings[0], "size": b.settings[1]} if b.settings else None,
        })
        if b.keep:
            manifest["builds"][-1]["keep"] = [{"offset": offset, "size": size} for offset, size in b.keep]
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    sums = [f"{f['sha256']}  {f['path']}" for build in manifest["builds"] for f in (build["image"], build["app"])]
    licenses = manifest["licenses"]
    sums.append(f"{licenses['sha256']}  {licenses['path']}")
    (out / "SHA256SUMS").write_text("\n".join(sums) + "\n", encoding="utf-8")
    return manifest


def changelog_section(changelog: str, version: str) -> str:
    """The body of CHANGELOG.md's "## <version>" section, or an empty string."""
    m = re.search(rf"(?ms)^## {re.escape(version)}\s*$\n(.*?)(?=^## |\Z)", changelog)
    return m.group(1).strip() if m else ""


def release_notes(manifest: dict, commit: str | None = None, changelog: str | None = None) -> str:
    version = manifest["version"]
    changes = changelog_section(changelog, version) if changelog else ""
    changes = f"\n{changes}\n" if changes else ""
    rows = "\n".join(f"| {b['title']} | `{b['image']['path']}` | `{b['app']['path']}` |" for b in manifest["builds"])
    chips = sorted({b["chip"].lower().replace("-", "") for b in manifest["builds"]})
    kept = [b["title"] for b in manifest["builds"] if b.get("keep")]
    factory = "" if not kept else (
        f"\n**Don't write the full image of {', '.join(kept)} with esptool:** it would erase the "
        "board's factory data. Use the browser installer, which writes around it.\n")
    plugin = "" if not commit else f"""
**The Hermes plugin from the same commit:**

```bash
hermes plugins install {GIT_URL}#plugin --ref {commit} --enable
```
"""
    return f"""Hermes Gadget firmware {version}.
{changes}
**Install from your browser:** {INSTALLER_URL} (Chrome or Edge, over USB). It checks the board before \
writing, and a device you reinstall keeps its settings.

| Board | Full image | Over-the-air update |
|---|---|---|
{rows}

**Flash with esptool:** `python -m esptool --chip {chips[0] if len(chips) == 1 else '<chip>'} write-flash 0x0 \
hermes-gadget-<board>-{version}.bin`. This also erases the device's settings, so it pairs again as a new device.
{factory}
**Update a running device:** `hermes gadget update <device> hermes-gadget-<board>-{version}-app.bin`.
{plugin}
Checksums are in `SHA256SUMS`. License texts and notices are in `hermes-gadget-{version}-licenses.zip`.
Every file has a GitHub build provenance attestation. Check a download with `gh attestation verify <file> --repo Adolanium/hermes-gadget-sdk`.
"""


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--board", action="append", default=[],
                   help="A board profile or published installer ID (repeatable)")
    p.add_argument("--all", action="store_true", help="Every board profile")
    p.add_argument("--build-root", type=Path, help="Directory containing one ESP-IDF build per profile (default: build/)")
    p.add_argument("--build-dir", type=Path, help="An ESP-IDF build directory for a single board")
    p.add_argument("--out", required=True, type=Path, help="Directory for the release files")
    p.add_argument("--project", type=Path, default=PROJECT_DIR, help="The firmware/esp32 directory")
    p.add_argument("--expect-version", help="Fail unless the firmware reports this version (e.g. from the tag)")
    p.add_argument("--notes", type=Path, help="Also write release notes (Markdown) to this file")
    p.add_argument("--commit", help="The release's commit, for the pinned plugin install in the notes")
    p.add_argument("--changelog", type=Path, help="CHANGELOG.md; its section for this version opens the notes")
    p.add_argument("--notices", type=Path, action="append", default=[],
                   help="A directory of another build's notices for the license archive (repeatable)")
    args = p.parse_args(argv)
    if not args.all and not args.board:
        p.error("give --all, --board or both")

    try:
        known = profiles(args.project)
        aliases = {release_id(name): name for name in known}
        boards = list(known) if args.all else []
        for board in args.board:
            name = board if board in known else aliases.get(board)
            if name is None:
                raise PackageError(f"unknown board profile: {board}")
            if name not in boards:
                boards.append(name)
        if not boards:
            raise PackageError(f"no board profiles in {args.project / 'boards'}")
        if args.build_dir and (len(boards) != 1 or args.build_root):
            p.error("--build-dir requires one board and cannot be combined with --build-root")
        build_root = args.build_root or args.project / "build"
        builds = [build_for(known[board], args.build_dir or build_root / board) for board in boards]
        if args.expect_version and any(build.version != args.expect_version for build in builds):
            version = next(build.version for build in builds if build.version != args.expect_version)
            raise PackageError(f"the firmware reports {version}, not {args.expect_version}; "
                               "update PROJECT_VER in firmware/esp32/CMakeLists.txt")
        manifest = write_release(builds, args.out, args.project, args.notices)
    except (PackageError, OSError, ValueError) as exc:
        print(f"package_release: {exc}", file=sys.stderr)
        return 1
    if args.notes:
        changelog = args.changelog.read_text(encoding="utf-8") if args.changelog else None
        args.notes.write_text(release_notes(manifest, args.commit, changelog), encoding="utf-8")
    for build in manifest["builds"]:
        print(f"package_release: {build['image']['path']} ({build['image']['size'] // 1024} KB), "
              f"{build['app']['path']} ({build['app']['size'] // 1024} KB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
