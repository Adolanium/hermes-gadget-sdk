"""The phone setup page as the firmware build stores it."""

import gzip
import re
import shutil
import subprocess
from pathlib import Path

import pytest

MAIN = Path(__file__).parents[1] / "firmware/esp32/main"


@pytest.mark.skipif(not shutil.which("cmake"), reason="needs CMake")
def test_the_stored_page_unpacks_to_the_page_the_browser_tests_use(tmp_path):
    subprocess.run(["cmake", "-P", MAIN / "wifi_setup_page.cmake"], cwd=tmp_path, check=True)
    header = (tmp_path / "wifi_setup_page.hpp").read_text(encoding="utf-8")
    stored = bytes(int(byte, 16) for byte in re.findall(r"0x([0-9a-f]{2}),", header))
    assert gzip.decompress(stored) == (MAIN / "wifi_setup.html").read_bytes()
