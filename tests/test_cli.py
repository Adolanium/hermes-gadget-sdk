"""hermes-gadget serial commands, against a fake console."""

from __future__ import annotations

import ast
import argparse
import json

import pytest

from fakes.esp_console import respond
from hermes_gadget import cli


class FakeConsole:
    """Answers console lines like the firmware's REPL: echo, then the reply, a few bytes per read."""

    def __init__(self, replies: dict[str, str], chunk: int = 97):
        self.replies = replies
        self.chunk = chunk
        self.pending = b""

    def write(self, data: bytes) -> None:
        line = data.decode().strip()
        self.pending += f"gadget> {line}\n{self.replies[line]}\n".encode()

    def read(self, n: int) -> bytes:
        size = min(n, self.chunk)
        out, self.pending = self.pending[:size], self.pending[size:]
        return out

    def reset_input_buffer(self) -> None:
        self.pending = b""

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False


REPORT = {
    "device_id": "hg-0123456789abcdef", "board": "esp32s3-touch-amoled-1.75", "firmware": "0.1.0",
    "reset_reason": "brownout", "uptime_s": 42,
    "parts": {"display": "co5300", "microphone": "es7210", "speaker": "es8311", "touch": True, "key": False},
    "i2c": ["0x18", "0x20", "0x34", "0x40", "0x5a"],
    "wifi": {"joined": True, "ssid": "Home", "rssi": -61, "ip": "192.168.1.42"},
    "connection": {"attempts": 3, "last_close": "connection error"},
    "app": {"phase": "connecting", "paired": False, "server": "ws://192.168.1.20:8765/gadget"},
    "stacks": [{"name": f"task{i}", "stack_free": 1000 + i} for i in range(20)],  # a reply many reads long
}


@pytest.fixture
def console(monkeypatch):
    def install(replies):
        fake = FakeConsole(replies)
        monkeypatch.setattr(cli, "_serial", lambda port, baud: fake)
        monkeypatch.setattr(cli.time, "sleep", lambda s: None)
        return fake

    return install


def test_serial_command_waits_for_the_whole_line():
    fake = FakeConsole({"status": "@status " + json.dumps(REPORT)}, chunk=13)
    assert json.loads(cli._serial_command(fake, "status")[len("@status "):]) == REPORT


def test_diag_saves_a_report_and_prints_a_summary(console, tmp_path, capsys):
    console({"diag": "@diag " + json.dumps(REPORT),
             "diag log": "I (310) hg.main: Hermes Gadget 0.1.0\nW (950) hg.codec: speaker missing\n@log end"})
    out_file = tmp_path / "report.txt"
    assert cli.main(["diag", "--port", "COM9", "--out", str(out_file)]) == 0

    text = out_file.read_text(encoding="utf-8")
    assert '"reset_reason": "brownout"' in text
    assert text.rstrip().endswith("I (310) hg.main: Hermes Gadget 0.1.0\nW (950) hg.codec: speaker missing")
    shown = capsys.readouterr().out
    assert "firmware 0.1.0 on esp32s3-touch-amoled-1.75 (hg-0123456789abcdef)" in shown
    assert "reset reason: brownout, up 42 s" in shown
    assert "parts: display co5300, microphone es7210, speaker es8311, touch yes, key no" in shown
    assert "I2C: 0x18, 0x20, 0x34, 0x40, 0x5a" in shown
    assert "Wi-Fi: joined Home (-61 dBm), 192.168.1.42" in shown
    assert "Hermes: connecting, not paired, last connection ended: connection error" in shown


def test_diag_summary_keeps_scan_notes_apart_from_addresses():
    report = dict(REPORT, i2c=["0x18", "timeout at 0x19", "0x34", "bus stuck at 0x41"])
    assert "I2C: 0x18, timeout at 0x19, 0x34, bus stuck at 0x41" in cli._diag_summary(report)


def test_diag_summary_survives_an_odd_list_of_wifi_networks():
    for odd in (None, 7, {}, {"networks": 7}, {"networks": [None, 3]}):
        assert not any("saved Wi-Fi" in line for line in cli._diag_summary(dict(REPORT, wifi_networks=odd)))
    report = dict(REPORT, wifi_networks={"networks": [{"ssid": "\x1b[2JX", "state": {}, "error": "\x1b[31m"}]})
    shown = "\n".join(cli._diag_summary(report))
    assert "1. ?[2JX" in shown and "\x1b" not in shown


def test_diag_explains_a_console_without_it(console, capsys):
    console({"diag": "@error unknown command (try: help)"})  # firmware older than diag
    assert cli.main(["diag", "--port", "COM9"]) == 1
    assert "No diag report from COM9 (@error unknown command" in capsys.readouterr().err


class EspBoard(FakeConsole):
    """A board's settings behind ESP-IDF's console, stored the way App::console parses `set`."""

    def __init__(self):
        super().__init__({})
        self.settings: dict[str, str] = {}

    def app(self, line: str) -> str:
        command, _, rest = line.partition(" ")
        if command == "set":
            key, _, value = rest.partition(" ")
            self.settings[key] = value.strip()
            return f"@ok {key}"
        return "@status {}" if command == "status" else "@error unknown command"

    def write(self, data: bytes) -> None:
        self.pending += respond(data.decode(), self.app).encode()


def _provision(monkeypatch, board, **values):
    monkeypatch.setattr(cli, "_serial", lambda port, baud: board)
    monkeypatch.setattr(cli.time, "sleep", lambda s: None)
    settings = {"wifi_ssid": None, "wifi_pass": None, "server": None, "token": None, "name": None, **values}
    return cli.cmd_provision(argparse.Namespace(port="COM5", baud=115200, **settings))


def test_provision_gets_every_character_through_the_console(monkeypatch):
    board = EspBoard()
    values = {"wifi_ssid": 'Home  "5G"', "wifi_pass": 'p\\a "s"  @ok', "server": "ws://192.168.1.20:8765/gadget",
              "name": "Desk Gadget"}
    assert _provision(monkeypatch, board, **values) == 0
    assert board.settings == values


def test_provision_refuses_what_the_console_would_drop(monkeypatch, capsys):
    board = EspBoard()
    assert _provision(monkeypatch, board, wifi_ssid="Café", wifi_pass="secret") == 2
    assert board.settings == {}
    assert "wifi_ssid: the board's console only takes printable ASCII" in capsys.readouterr().err


def test_script_power_readings_use_native_status(devserver, tmp_path, capsys):
    from hermes_gadget.sim import Simulator

    _, _, url = devserver()
    sim = Simulator(url=url, board="sim-240x240", state_dir=tmp_path / "device")
    script = tmp_path / "power.script"
    script.write_text(
        'wait ready 20\n'
        'console set battery_estimate liion\n'
        'console set battery_display percentage\n'
        'power {"battery_mv":3750,"charging":false}\n'
        'sleep 5.2\n'
        'status\n'
        'power {}\n'
        'sleep 5.2\n'
        'status\n'
        'power null\n'
        'sleep 5.2\n'
        'status\n',
        encoding="utf-8",
    )

    assert cli.run_script(sim, script) == 0
    captured = capsys.readouterr()
    reports = [ast.literal_eval(line) for line in captured.out.splitlines() if line.startswith("{")]
    assert [report["power"] for report in reports] == [
        {"available": True, "battery_mv": 3750, "charging": False},
        {"available": True},
        {"available": False},
    ]
    assert sim.power_status is None
    assert captured.err == ""


def test_the_faces_example_script_shows_each_expression(devserver, tmp_path, capsys, monkeypatch):
    from pathlib import Path

    from hermes_gadget.sim import Simulator

    _, _, url = devserver()
    sim = Simulator(url=url, state_dir=tmp_path / "device")
    script = Path(__file__).resolve().parents[1] / "examples" / "scripts" / "faces.txt"
    monkeypatch.chdir(tmp_path)  # the script saves its screenshots where it runs

    assert cli.run_script(sim, script) == 0
    captured = capsys.readouterr()
    assert captured.err == ""
    replies = [line for line in captured.out.splitlines() if line.startswith("@")]
    assert replies == ["@ok face happy", "@ok face confused", "@ok face alert", "@ok face sleepy",
                       '@face {"expression":"sleepy"}', '@face {"expression":"neutral"}']
    shots = {(tmp_path / f"face-{name}.png").read_bytes() for name in ("happy", "confused", "alert", "sleepy")}
    assert len(shots) == 4


@pytest.mark.parametrize("reading", [
    '{"battery_mv":',
    '[]',
    '42',
    '{"battery_present":1}',
    '{"charging":"yes"}',
    '{"external_power":0}',
    '{"battery_mv":true}',
    '{"battery_mv":3750.5}',
    '{"battery_mv":-1}',
    '{"battery_mv":65536}',
    '{"battery_percent":false}',
    '{"battery_percent":-1}',
    '{"battery_percent":101}',
    '{"battery_pct":50}',
])
def test_script_invalid_power_preserves_native_reading(
    reading, devserver, tmp_path, capsys, monkeypatch,
):
    from hermes_gadget.sim import Simulator

    _, _, url = devserver()
    sim = Simulator(url=url, board="sim-240x240", state_dir=tmp_path / "device")
    previous = {"battery_present": True, "battery_mv": 3750, "battery_percent": 0,
                "charging": False, "external_power": False}
    script = tmp_path / "invalid-power.script"
    script.write_text(
        f"power {json.dumps(previous)}\npower {reading}\n", encoding="utf-8",
    )
    snapshot = {}
    close = sim.close

    def capture_before_close():
        # Observe the actual HAL after its normal poll, before run_script destroys it.
        try:
            sim.run_for(5.2)
            snapshot.update(sim.status())
        finally:
            close()

    monkeypatch.setattr(sim, "close", capture_before_close)
    assert cli.run_script(sim, script) == 1
    captured = capsys.readouterr()
    assert f"{script}:2: invalid power reading:" in captured.err
    assert "Traceback" not in captured.err
    assert sim.power_status == previous
    assert snapshot["power"] == {"available": True, **previous}


def test_live_audio_without_the_extra_stops_instead_of_running_silent(monkeypatch, capsys):
    """--live-audio used to fall back to silence, so a recording captured nothing."""
    monkeypatch.setattr("hermes_gadget.sim.audio_io.sounddevice_available", lambda: False)
    args = argparse.Namespace(live_audio=True, headless=True, script=None, url="", board="sim-240x240",
                              name="Test Gadget", token="", state_dir=None)

    assert cli.cmd_sim(args) == 2
    assert "audio extra" in capsys.readouterr().err


def test_diag_summary_names_why_the_device_is_not_paired():
    report = dict(REPORT, app=dict(REPORT["app"], phase="online", unpaired_reason="routed"))
    assert "Hermes: online, not paired (routed), last connection ended: connection error" in cli._diag_summary(report)


def test_diag_summary_shows_a_stalled_touch_a_full_queue_and_the_last_crash():
    report = dict(REPORT,
                  touch={"controller": "cst816", "read_on": "poll", "reads": 900, "read_errors": 40,
                         "error_streak": 40, "last_read_ms_ago": 8200, "events": 310, "events_dropped": 3,
                         "task_ms_ago": 12},
                  events={"waiting": 96, "peak": 96, "depth": 96, "dropped": 17},
                  crash={"state": "saved", "task": "hg.touch", "pc": "0x42001234", "elf_sha256": "0123456789abcdef",
                         "this_build": False, "backtrace": ["0x42001234"]})
    summary = cli._diag_summary(report)
    assert ("touch: cst816 read on poll, 900 reads, 40 failed (40 in a row), last good read 8200 ms ago, "
            "task last ran 12 ms ago, 3 events dropped") in summary
    assert "event queue: 17 events dropped, peak 96 of 96" in summary
    assert ("last crash: task hg.touch at 0x42001234 (build 0123456789abcdef); "
            "the full report lists its backtrace") in summary


def test_diag_summary_says_when_the_app_task_did_not_answer():
    report = {"app": "not answering", "reset_reason": "software restart", "uptime_s": 40,
              "crash": {"state": "none"}, "touch": {"task_ms_ago": 5}}
    summary = cli._diag_summary(report)
    assert summary[-1] == "Hermes: the app task did not answer; this report comes from the port alone"
    assert not any(line.startswith("touch:") or line.startswith("last crash") for line in summary)


def test_pack_update_writes_an_image_hermes_gadget_update_takes(tmp_path, capsys):
    from hermes_gadget_plugin import ota

    program, out = tmp_path / "my-gadget", tmp_path / "my-gadget-0.3.0.bin"
    program.write_bytes(b"\x7fELF" + bytes(5000))
    assert cli.main(["pack-update", str(program), "--version", "0.3.0", "--board", "linux-handheld",
                     "--out", str(out)]) == 0
    assert "0.3.0 for linux-handheld, 5004 bytes of payload" in capsys.readouterr().out
    image = ota.inspect_image(out.read_bytes())
    assert (image.version, image.board, image.data[108:]) == ("0.3.0", "linux-handheld", program.read_bytes())

    refused = tmp_path / "refused.bin"
    assert cli.main(["pack-update", str(program), "--version", "0.3.0", "--board", "b" * 64,
                     "--out", str(refused)]) == 1
    assert "the image's board is longer than 63 bytes" in capsys.readouterr().err
    assert not refused.exists()

    # An image that can't be written is an error in one line, not a traceback.
    nowhere = tmp_path / "no-such-directory" / "image.bin"
    assert cli.main(["pack-update", str(program), "--version", "0.3.0", "--board", "linux-handheld",
                     "--out", str(nowhere)]) == 1
    assert f"Can't write {nowhere}:" in capsys.readouterr().err
