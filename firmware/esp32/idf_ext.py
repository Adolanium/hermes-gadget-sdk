"""Expose the installed BMGR action before IDF has a configured build."""

import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def action_extensions(base_actions, project_dir):
    # BMGR's global callback fills SDKCONFIG_DEFAULTS for a fresh build.
    # Tell CMake whether the caller had already set the environment variable.
    os.environ["HG_SDKCONFIG_DEFAULTS_UNSET"] = "0" if os.environ.get("SDKCONFIG_DEFAULTS") else "1"
    project = Path(project_dir)
    managed = project / "managed_components"
    extension = managed / "espressif__esp_board_manager/idf_ext.py"
    packs = ("esp_boards", "m5stack_boards", "esp_friends_boards")
    # A global BMGR extension may already have downloaded just the generator
    # and its default pack. Resolve the project manifest before selecting.
    if "bmgr" in sys.argv[1:] and (
        not extension.is_file() or not all((managed / f"espressif__{pack}").is_dir() for pack in packs)
    ):
        idf = Path(os.environ["IDF_PATH"]) / "tools/idf.py"
        build = project / "build"
        build.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="bmgr-deps-", dir=build) as temporary:
            args = [sys.executable, str(idf), "-C", str(project), "-B", temporary,
                    "-D", f"SDKCONFIG={Path(temporary) / 'sdkconfig'}",
                    "-D", "HG_BMGR_BOOTSTRAP=ON", "reconfigure"]
            subprocess.run(args, check=True)
    # Standard discovery handles configured builds. Expose the same action
    # from the managed component when selecting a board before the first build.
    if "bmgr" in base_actions.get("actions", {}) or not extension.is_file():
        return {}

    spec = importlib.util.spec_from_file_location("hermes_bmgr_idf_extension", extension)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module.action_extensions(base_actions, project_dir)
