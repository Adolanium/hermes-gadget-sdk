"""Repository paths and Board Manager selections shared by the firmware tools."""

from __future__ import annotations

import re
from pathlib import Path

from check_config import parse

PROJECT_DIR = Path(__file__).resolve().parent.parent
MANAGED_BOARD_PACKS = ("espressif__esp_boards", "espressif__m5stack_boards", "espressif__esp_friends_boards")


def profiles(project: Path) -> dict[str, Path]:
    return {path.parent.name: path.parent for path in sorted((project / "boards").glob("*/sdkconfig.defaults"))}


def sdkconfig_values(path: Path) -> dict[str, str]:
    return {symbol: value.strip('"') for _, symbol, value in parse(path)}


def board_selection(profile: Path) -> str:
    """Read the release profile's BMGR package name."""
    path = profile / "bmgr.env"
    match = re.fullmatch(r"BMGR_BOARD=([A-Za-z0-9_]+)\n?", path.read_text(encoding="utf-8"))
    if not match:
        raise ValueError(f"{path}: expected a single BMGR_BOARD=<package> assignment")
    return match[1]
