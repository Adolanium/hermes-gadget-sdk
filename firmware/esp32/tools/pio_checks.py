"""PlatformIO hook: check the app's room in its flash slot after every build.

The sdkconfig check runs from CMakeLists.txt, which PlatformIO configures too.
"""

from __future__ import annotations

import os
import subprocess
from pathlib import Path

_partitions = os.path.join("$BUILD_DIR", "partitions.bin")
_firmware = os.path.join("$BUILD_DIR", "${PROGNAME}.bin")


def _tailnet_enabled(sdkconfig: Path) -> bool:
    if not sdkconfig.is_file():
        return False
    for line in sdkconfig.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.strip() == "CONFIG_HG_TAILNET=y":
            return True
    return False


def _sdkconfig_path(env) -> Path:
    project_dir = Path(env.subst("$PROJECT_DIR"))
    pioenv = env.subst("$PIOENV")
    if pioenv:
        candidate = project_dir / f"sdkconfig.{pioenv}"
        if candidate.is_file():
            return candidate
    return Path(env.subst("$BUILD_DIR")) / "sdkconfig"


def size_check_command(target_path: str, env) -> list[str]:
    script = os.path.join(env.subst("$PROJECT_DIR"), "tools", "check_size.py")
    cmd = [
        env.subst("$PYTHONEXE"),
        script,
        "--app",
        target_path,
        "--partitions",
        env.subst(_partitions),
    ]
    if _tailnet_enabled(_sdkconfig_path(env)):
        # Experimental tailnet builds (e.g. AMOLED-1.75C with TailTiny) fit the
        # fixed OTA slot with ~7% free; keep 10% for shipped builds (#329).
        cmd.extend(["--min-free", "5"])
    return cmd


def _check_size(target, source, env):
    return subprocess.call(size_check_command(str(target[0]), env))


try:
    Import("env")  # noqa: F821 - provided by SCons
except NameError:
    pass
else:
    env.Depends(_firmware, _partitions)  # noqa: F821
    env.AddPostAction(_firmware, _check_size)  # noqa: F821
