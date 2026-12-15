"""The BMGR profiles a pull request's firmware build covers."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "firmware" / "esp32" / "tools"))
import ci_boards  # noqa: E402


@pytest.fixture
def project(tmp_path):
    root = tmp_path / "firmware" / "esp32"
    for profile, selection in {
        "alpha": "BMGR_BOARD=vendor_alpha\n",
        "beta": "BMGR_BOARD=vendor_Beta\n",
        "p4": "BMGR_BOARD=vendor_p4\n",
    }.items():
        board = root / "boards" / profile
        board.mkdir(parents=True)
        (board / "sdkconfig.defaults").write_text('CONFIG_IDF_TARGET="esp32s3"\n', encoding="utf-8")
        (board / "bmgr.env").write_text(selection, encoding="utf-8")
    return root


def test_without_a_base_every_board_is_built(project):
    assert ci_boards.select(project, None) == {"idf": ["alpha", "beta", "p4"]}


@pytest.mark.parametrize(
    "paths, expected",
    [
        (["firmware/esp32/boards/beta/board.json"], ["beta"]),
        (["firmware/esp32/components/board_overlays/vendor_p4/board_delta.yaml"], ["p4"]),
        (["firmware/esp32/components/boards/vendor_Beta/board_devices.yaml"], ["beta"]),
        (["firmware/esp32/boards/p4/bmgr.env", "firmware/esp32/components/boards/vendor_alpha/setup_device.c"],
         ["alpha", "p4"]),
        (["firmware/esp32/components/boards/unreferenced/board_devices.yaml"], []),
        (["firmware/esp32/components/boards/README.md"], []),
        (["firmware/esp32/boards/removed/sdkconfig.defaults"], []),
        (["firmware/tests/test_app.cpp", "plugin/cli.py"], []),
    ],
)
def test_board_specific_files_select_the_profiles_that_use_them(project, paths, expected):
    assert ci_boards.select(project, "base", paths) == {"idf": expected}


@pytest.mark.parametrize("path", [
    "firmware/esp32/main/board.cpp", "firmware/esp32/main/Kconfig.projbuild",
    "firmware/esp32/main/idf_component.yml", "firmware/drivers/codec.cpp",
    "firmware/core/src/app.cpp", "firmware/esp32/components/tailtiny/CMakeLists.txt",
    "firmware/esp32/tools/build_board.py", "firmware/esp32/sdkconfig.defaults",
    "firmware/esp32/partitions-16mb.csv", "firmware/esp32/CMakeLists.txt",
    "firmware/esp32/components/boards/hg_bmgr_box_touch.h", "firmware/esp32/idf_ext.py",
    ".github/workflows/ci.yml", ".github/workflows/release.yml",
])
def test_shared_firmware_or_build_changes_select_every_board(project, path):
    assert ci_boards.select(project, "base", [path]) == {"idf": ["alpha", "beta", "p4"]}


def test_all_37_profiles_are_discoverable():
    every = ci_boards.select(ci_boards.PROJECT_DIR, None)["idf"]
    assert len(every) == 37
    assert {"esp-mosaico", "esp32-s3-box-3", "crowpanel-5.0", "waveshare-esp32s3-lcd-154"} <= set(every)
    assert not {"bmgr-esp-mosaico", "bmgr-s3-box-3"} & set(every)
