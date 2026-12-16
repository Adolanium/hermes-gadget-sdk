#!/usr/bin/env python3
"""Generate a Hermes board with ESP Board Manager and build it with ESP-IDF 6.1."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path

import check_size
from board_profiles import MANAGED_BOARD_PACKS, PROJECT_DIR, board_selection, profiles, sdkconfig_values
from package_release import PackageError, read_flash_files, verify_elf, verify_identity


@contextmanager
def build_lock(project: Path):
    # BMGR writes to the project's shared components/gen_bmgr_codes directory.
    lock_path = project / "build" / ".hermes-build.lock"
    lock_path.parent.mkdir(exist_ok=True)
    with lock_path.open("ab") as lock:
        try:
            if os.name == "nt":
                import msvcrt

                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            raise PackageError(f"cannot lock {project} for a board build: {exc}") from exc
        yield


def size_check_args(app: Path, partition_table: Path, sdkconfig: dict[str, str]) -> list[str]:
    args = ["--app", str(app), "--partitions", str(partition_table)]
    if sdkconfig.get("CONFIG_HG_TAILNET") == "y":
        # TailTiny can leave about 7% free in the fixed OTA slot (#329).
        args.extend(["--min-free", "5"])
    return args


def build_board(project: Path, name: str, build: Path, jobs: int | None) -> None:
    profile = profiles(project).get(name)
    if profile is None:
        raise PackageError(f"unknown board profile: {name}")
    package = board_selection(profile)
    defaults = profile / "sdkconfig.defaults"
    target = sdkconfig_values(defaults).get("CONFIG_IDF_TARGET")
    if not target:
        raise PackageError(f"{defaults} has no CONFIG_IDF_TARGET")
    if not (idf_path := os.environ.get("IDF_PATH")) or not (idf := Path(idf_path) / "tools/idf.py").is_file():
        raise PackageError("activate ESP-IDF 6.1 before building a board")

    env = os.environ.copy()
    env.pop("SDKCONFIG_DEFAULTS", None)
    env["IDF_TARGET"] = target
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    if jobs is not None:
        env["IDF_PY_BUILD_JOBS"] = str(jobs)

    command = [sys.executable, str(idf), "-C", str(project)]
    defaults_arg = f"SDKCONFIG_DEFAULTS={project / 'sdkconfig.defaults'};{defaults}"

    def config_args(directory: Path) -> list[str]:
        return ["-B", str(directory), "-D", f"SDKCONFIG={directory / 'sdkconfig'}", "-D", defaults_arg,
                "-D", f"IDF_TARGET={target}"]

    managed = project / "managed_components"
    bmgr = managed / "espressif__esp_board_manager"
    managed_packs = [managed / name for name in MANAGED_BOARD_PACKS]
    board_roots = [project / "components/boards", *managed_packs]
    with build_lock(project):
        # BMGR 0.7.6 can replace this file on a board switch. The build owns a separate sdkconfig.
        if (project / "sdkconfig").exists():
            raise PackageError(f"move the existing {project / 'sdkconfig'} out of the project before switching boards")
        if not (bmgr / "idf_ext.py").is_file() or not all(path.is_dir() for path in managed_packs):
            with tempfile.TemporaryDirectory(prefix="bmgr-deps-", dir=project / "build") as bootstrap:
                subprocess.run([*command, *config_args(Path(bootstrap)), "-D", "HG_BMGR_BOOTSTRAP=ON", "reconfigure"],
                               cwd=project, env=env, check=True)
        if not (bmgr / "idf_ext.py").is_file() or not all(path.is_dir() for path in managed_packs):
            raise PackageError("Board Manager or one of its three managed board packs is missing after bootstrap")
        if not any((root / package / "board_info.yaml").is_file() for root in board_roots):
            raise PackageError(f"BMGR board {package} is absent from the managed and project board packs")

        subprocess.run([*command, "bmgr", "-b", package, "--skip-sdkconfig-check"],
                       cwd=project, env=env, check=True)

        generated = project / "components/gen_bmgr_codes/board_manager.defaults"
        board = sdkconfig_values(generated)
        if board.get("CONFIG_ESP_BOARD_NAME") != package or board.get("CONFIG_IDF_TARGET") != target:
            raise PackageError(f"{generated} does not describe {package} for {target}")
        # Project CMake applies and checks the generated defaults between the base and profile defaults.
        subprocess.run([*command, *config_args(build), "-D", "HG_BMGR_BOOTSTRAP=OFF", "build"],
                       cwd=project, env=env, check=True)
        chip, parts = read_flash_files(build)
        if chip != target:
            raise PackageError(f"{build} was built for {chip}, expected {target}")
        app = parts["app"][1]
        partition_table = parts["partition-table"][1]
        sdkconfig = sdkconfig_values(build / "sdkconfig")
        if check_size.main(size_check_args(app, partition_table, sdkconfig)):
            raise PackageError(f"{name} failed the OTA slot size check")
        version, identity = verify_identity(app.read_bytes(), profile, sdkconfig)
        verify_elf(app)
        print(f"build_board: {name} ({target}) {version}, HGBOARD={identity}, {app.stat().st_size} bytes")
        print(f"build_board: {build}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", help="A board profile under boards/")
    parser.add_argument("-B", "--build-dir", type=Path, help="Build directory (default: build/<profile>)")
    parser.add_argument("--jobs", type=int, help="Maximum number of parallel ESP-IDF build jobs")
    parser.add_argument("--project", type=Path, default=PROJECT_DIR, help="The firmware/esp32 directory")
    args = parser.parse_args(argv)
    if args.jobs is not None and args.jobs < 1:
        parser.error("--jobs must be a positive integer")
    project = args.project.resolve()
    build = (args.build_dir or project / "build" / args.board).resolve()
    try:
        build_board(project, args.board, build, args.jobs)
    except (PackageError, OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"build_board: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
