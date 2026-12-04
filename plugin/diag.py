"""Hand off a diagnostics request from the local CLI to its gateway process."""

from __future__ import annotations

import json
import tempfile
import time
from pathlib import Path

from .protocol import DEVICE_ID_RE

REQUEST_TIMEOUT_S = 20.0


def request_report(directory: Path, device_id: str) -> dict:
    root = directory / "diagnostics"
    root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="report-", dir=root) as request_dir:
        request = Path(request_dir) / "device"
        tmp = request.with_suffix(".tmp")
        tmp.write_text(device_id, encoding="ascii")
        tmp.replace(request)
        result = request.with_name("result.json")
        deadline = time.monotonic() + REQUEST_TIMEOUT_S
        while time.monotonic() < deadline:
            try:
                return json.loads(result.read_text(encoding="utf-8"))
            except FileNotFoundError:
                time.sleep(0.15)
    return {"error": "The gateway didn't answer. Check that the Gadget platform is running."}


def pending_reports(directory: Path):
    now = time.time()
    for folder in (directory / "diagnostics").glob("report-*"):
        try:
            if now - folder.stat().st_mtime > 2 * REQUEST_TIMEOUT_S:
                for name in ("device", "device.tmp", "running", "result.json", "result.tmp"):
                    (folder / name).unlink(missing_ok=True)
                folder.rmdir()
                continue
            request = folder / "device"
            with request.open(encoding="ascii") as f:
                device_id = f.read(64)
            if not DEVICE_ID_RE.fullmatch(device_id):
                continue
            claimed = request.rename(folder / "running")
        except (OSError, UnicodeError):
            continue
        yield claimed, device_id


def complete_report(request: Path, result: dict) -> None:
    tmp = request.with_name("result.tmp")
    try:
        tmp.write_text(json.dumps(result), encoding="utf-8")
        tmp.replace(request.with_name("result.json"))
    except FileNotFoundError:
        pass  # The CLI already stopped waiting and removed its temporary directory.
