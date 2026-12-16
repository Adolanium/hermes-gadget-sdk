#!/usr/bin/env python3
"""Stage an ESP-IDF board's release inputs for packaging on another runner.

    python tools/stage_idf_build.py crowpanel-p4-101 build/crowpanel-p4-101 --out build/staged
    python tools/package_release.py --board crowpanel-p4-101 --build-root build/staged --out dist

Use --notices DIR to copy the build's driver and ESP-IDF notices to DIR/<profile>.
"""

from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

from board_profiles import PROJECT_DIR, profiles
from package_release import PackageError, build_for, build_notices, read_flash_files, verify_elf


def stage(project: Path, board: str, build: Path, out: Path, notices: Path | None = None) -> Path:
    profile = profiles(project).get(board)
    if profile is None:
        raise PackageError(f"unknown board profile: {board}")
    build_for(profile, build)
    _, parts = read_flash_files(build)
    elf = verify_elf(parts["app"][1])

    dest = out / board
    for source in [*(file for _, file in parts.values()), elf, build / "sdkconfig"]:
        target = dest / source.resolve().relative_to(build.resolve())
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
    if notices:
        for source, name in build_notices(project):
            target = notices / board / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
    shutil.copyfile(build / "flasher_args.json", dest / "flasher_args.json")
    return dest


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("board", help="A board profile under boards/")
    parser.add_argument("build", type=Path, help="The ESP-IDF build directory (-B)")
    parser.add_argument("--out", type=Path, required=True, help="Stage the build under this directory")
    parser.add_argument("--project", type=Path, default=PROJECT_DIR, help="The firmware/esp32 directory")
    parser.add_argument("--notices", type=Path, help="Also copy the build's notices under this directory")
    args = parser.parse_args(argv)
    try:
        out = stage(args.project, args.board, args.build, args.out, args.notices)
    except (PackageError, OSError, ValueError) as exc:
        print(f"stage_idf_build: {exc}", file=sys.stderr)
        return 1
    print(f"stage_idf_build: {args.board} staged in {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
