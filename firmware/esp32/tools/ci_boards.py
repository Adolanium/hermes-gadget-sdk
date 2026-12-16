#!/usr/bin/env python3
"""Pick the ESP-IDF firmware profiles a pull request's diff can affect.

A change under boards/<profile>/ selects that profile. A change to a BMGR
package or overlay selects the profiles that name the package in bmgr.env.
Changes to shared firmware and build tooling select every profile.

    python tools/ci_boards.py --base <sha>  # compare with the PR base
    python tools/ci_boards.py              # every profile, sorted by name
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
from pathlib import Path, PurePosixPath

from board_profiles import PROJECT_DIR, board_selection, profiles

ALL_PATHS = re.compile(
    r"^(?:\.github/workflows/(?:ci|release)\.yml$|firmware/(?:CMakeLists\.txt$|core/|drivers/|esp32/"
    r"(?:main/|tools/|sdkconfig\.defaults$|partitions[^/]*\.csv$|CMakeLists\.txt$|idf_ext\.py$|dependencies\.lock$)))"
)


def select(project: Path, base: str | None, files: list[str] | None = None) -> dict[str, list[str]]:
    every = profiles(project)
    if base is None:
        return {"idf": list(every)}
    if files is None:
        diff = subprocess.run(
            ["git", "-C", str(project.parent.parent), "diff", "--no-renames", "--name-only", "-z", f"{base}...HEAD"],
            check=True, capture_output=True, text=True,
        )
        files = diff.stdout.split("\0")
    if any(ALL_PATHS.match(path) for path in files):
        return {"idf": list(every)}

    picked = set()
    packages = set()
    for path in files:
        parts = PurePosixPath(path).parts
        if len(parts) >= 5 and parts[:3] == ("firmware", "esp32", "boards"):
            picked.add(parts[3])
        elif parts[:3] == ("firmware", "esp32", "components"):
            if len(parts) >= 6 and parts[3] in {"boards", "board_overlays"}:
                packages.add(parts[4])
            elif parts[3:] != ("boards", "README.md"):
                return {"idf": list(every)}
    for name, profile in every.items():
        if packages and board_selection(profile) in packages:
            picked.add(name)
    return {"idf": [name for name in every if name in picked]}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--base", help="Compare HEAD with this commit; without it, every profile")
    parser.add_argument("--project", type=Path, default=PROJECT_DIR, help="The firmware/esp32 directory")
    args = parser.parse_args(argv)
    print(json.dumps(select(args.project.resolve(), args.base)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
