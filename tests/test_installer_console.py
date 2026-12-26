"""The browser installer's console client (site/src/lib/console.js) against the real firmware core,
with a model of ESP-IDF's console between them (tests/fakes/esp_console.py)."""

from __future__ import annotations

import json
import shutil
import subprocess
import threading

import pytest

from conftest import REPO, requires_sim
from fakes.esp_console import respond
from hermes_gadget import cli

pytestmark = [requires_sim, pytest.mark.skipif(shutil.which("node") is None, reason="needs Node.js")]

# Values that only survive the console when quoted and escaped.
SETTINGS = {
    "wifi_ssid": 'Home  "5G"',
    "wifi_pass": 'p\\a "s"  @ok',
    "server": "ws://192.168.1.20:8765/gadget",
    "name": "Desk Gadget",
}


def _serve(node: subprocess.Popen, sim) -> None:
    """The board's side of the serial line: boot noise, a swallowed first command, then echo and reply."""
    node.stdin.write(b"I (312) hg.main: Hermes Gadget 0.1.0 on sim\nW (318) hg.wifi: no Wi-Fi configured\n")
    node.stdin.flush()
    swallowed, pending = False, b""
    while chunk := node.stdout.read1(256):
        pending += chunk
        while b"\n" in pending:
            raw, pending = pending.split(b"\n", 1)
            if not swallowed:  # ESP-IDF eats input while it probes the terminal at startup
                swallowed = True
                continue
            node.stdin.write(respond(raw.decode("latin-1"), sim.console).encode("latin-1"))
            node.stdin.flush()


def test_installer_settings_reach_the_core_intact(make_sim, tmp_path):
    sim = make_sim("")
    result = tmp_path / "result.json"
    node = subprocess.Popen(["node", str(REPO / "site" / "test" / "console-cli.mjs"), json.dumps(SETTINGS), str(result)],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    board = threading.Thread(target=_serve, args=(node, sim), daemon=True)
    board.start()
    try:
        assert node.wait(timeout=30) == 0, json.loads(result.read_text(encoding="utf-8")).get("error")
    finally:
        node.kill()
    board.join(timeout=5)

    report = json.loads(result.read_text(encoding="utf-8"))
    assert report["before"]["device_id"].startswith("hg-")
    assert (report["after"]["server"], report["after"]["name"]) == (SETTINGS["server"], SETTINGS["name"])
    for key in ("wifi_ssid", "server", "name"):
        assert json.loads(sim.console(f"get {key}")[len("@value "):])["value"] == SETTINGS[key]
    assert sim.storage.get("wifi_pass") == SETTINGS["wifi_pass"]  # `get` only says "<set>" for secrets
    assert any(line.startswith("I (312) hg.main") for line in report["lines"])  # boot noise passed through

    # The page's diagnostics report is the core's own `diag` answer; the simulator keeps no log.
    diagnostics = report["diagnostics"]
    assert diagnostics["report"] == json.loads(sim.console("diag")[len("@diag "):]) | {
        "connection": diagnostics["report"]["connection"], "app": diagnostics["report"]["app"]}
    assert (diagnostics["report"]["device_id"], diagnostics["report"]["app"]["server"]) == (
        report["before"]["device_id"], SETTINGS["server"])
    assert diagnostics["log"] == ["@error this device keeps no log"]


class _Board:
    """A serial port with the real core behind a model of ESP-IDF's console."""

    def __init__(self, sim):
        self.sim, self.out, self.lines = sim, b"", []

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        pass

    def reset_input_buffer(self):
        self.out = b""

    def write(self, data: bytes):
        for line in data.decode("ascii").splitlines():  # the console takes nothing else
            assert len(line) < 256  # port_console.cpp max_cmdline_length
            self.lines.append(line)
            # The board echoes the line, password and all, before it answers.
            self.out += respond(line, self.sim.console).encode()

    def read(self, _size: int) -> bytes:
        data, self.out = self.out, b""
        return data


def _wifi(monkeypatch, board, *argv, password=None):
    monkeypatch.setattr(cli, "_serial", lambda port, baud: board)
    monkeypatch.setattr(cli.time, "sleep", lambda s: None)
    monkeypatch.setattr("sys.stdin.isatty", lambda: password is not None, raising=False)
    monkeypatch.setattr("getpass.getpass", lambda prompt: password)
    return cli.main(["wifi", *argv, "--port", "COM5"])


def test_wifi_command_saves_any_name_and_password_exactly(make_sim, monkeypatch, capsys):
    sim = make_sim("ws://127.0.0.1:9/gadget")
    board = _Board(sim)
    secret = 'pa ss"wo\\rd \'$x'
    phone = "Shaun\u2019s iPhone"
    assert _wifi(monkeypatch, board, "add", "Home", password="password1") == 0
    assert _wifi(monkeypatch, board, "add", phone, password=secret + "\r\n") == 0
    assert _wifi(monkeypatch, board, "add", 'A "quoted" name', "--open") == 0
    assert _wifi(monkeypatch, board, "add", "\u2615" * 10, password='"' * 63) == 0  # the longest line
    saved = json.loads(sim.storage.get("wifi_nets"))
    assert [(n["ssid"], n["pass"]) for n in saved] == [
        ("Home", "password1"), (phone, secret), ('A "quoted" name', ""), ("\u2615" * 10, '"' * 63)]
    assert _wifi(monkeypatch, board, "move", phone, "1") == 0
    assert sim.storage.get("wifi_ssid") == phone and sim.storage.get("wifi_pass") == secret
    assert _wifi(monkeypatch, board, "forget", "Home") == 0
    capsys.readouterr()
    assert _wifi(monkeypatch, board, "list") == 0
    assert capsys.readouterr().out.splitlines()[:2] == [f"1. {phone}", '2. A "quoted" name']


def test_wifi_command_keeps_the_password_off_the_screen(make_sim, monkeypatch, capsys):
    board = _Board(make_sim("ws://127.0.0.1:9/gadget"))
    assert _wifi(monkeypatch, board, "add", "Home", password="hunter2-hunter2") == 0
    assert _wifi(monkeypatch, board, "add", "Home2", password="shorty7") == 1  # refused by the board
    shown = capsys.readouterr()
    assert "hunter2" not in shown.out + shown.err and "shorty7" not in shown.out + shown.err
    assert "8..63" in shown.err
    # Without a terminal the prompt would show it: nothing is asked and nothing sent.
    sent = len(board.lines)
    with pytest.raises(SystemExit, match="terminal"):
        _wifi(monkeypatch, board, "add", "Cafe")
    with pytest.raises(SystemExit, match="--open"):
        _wifi(monkeypatch, board, "add", "Cafe", password="")
    with pytest.raises(SystemExit, match="ASCII"):
        _wifi(monkeypatch, board, "add", "Cafe", password="p\u00e4ssword")
    assert len(board.lines) == sent


def test_diag_and_wifi_list_say_why_a_network_is_not_joined(make_sim, monkeypatch, capsys, tmp_path):
    board = _Board(make_sim("ws://127.0.0.1:9/gadget"))
    for name in ("Home", "Shauns iPhone", "Work", "Cafe"):
        assert _wifi(monkeypatch, board, "add", name, password="hunter2-hunter2") == 0
    board.sim.set_wifi({"current": "Home", "seen": {"Home": -52, "Work": -60}, "passed_over": ["Cafe"], "scan_s": 12,
                        "failed": {"Work": "reason 202 auth failed", "Cafe": "no IP address in 20 s"}})
    capsys.readouterr()
    assert _wifi(monkeypatch, board, "list") == 0
    assert capsys.readouterr().out.splitlines() == [
        "1. Home  (connected, -52 dBm)", "2. Shauns iPhone  (away)",
        "3. Work  (in range, -60 dBm, last join failed 0 s ago: reason 202 auth failed)",
        "4. Cafe  (skipped for now, last join failed 0 s ago: no IP address in 20 s)"]
    saved = tmp_path / "report.txt"
    assert cli.main(["diag", "--port", "COM5", "--out", str(saved)]) == 0
    out = capsys.readouterr().out
    assert ("saved Wi-Fi networks, last scan 12 s ago:\n"
            "  1. Home  (connected, -52 dBm)\n"
            "  2. Shauns iPhone  (away: that scan didn't see this name, not joined yet)\n"
            "  3. Work  (in range, -60 dBm, last join failed 0 s ago: reason 202 auth failed)\n"
            "  4. Cafe  (skipped for now, last join failed 0 s ago: no IP address in 20 s)\n") in out
    assert "hunter2" not in saved.read_text(encoding="utf-8") + out


@pytest.mark.parametrize("last, code, said", [
    ({"current": "Shauns iPhone", "seen": {}}, 0, "connected to Shauns iPhone (0 dBm)"),
    ({"seen": {}, "failed": {"Shauns iPhone": "reason 201 no AP found"}}, 1, "Shauns iPhone wasn't seen: reason 201 no AP found"),
    ({"seen": {}, "failed": {"Shauns iPhone": "reason 202 auth failed"}}, 1, "joining Shauns iPhone failed: reason 202 auth failed"),
    ({"seen": {}}, 1, "no result yet"),
])
def test_wifi_jump_waits_for_the_outcome(make_sim, monkeypatch, capsys, last, code, said):
    board = _Board(make_sim("ws://127.0.0.1:9/gadget"))
    for name in ("Home", "Shauns iPhone"):
        assert _wifi(monkeypatch, board, "add", name, password="password1") == 0
    board.sim.set_wifi({"joining": "Shauns iPhone", "seen": {}})
    console, lists = board.sim.console, []

    def answer(line):
        if line == 'wifi "list"':
            lists.append(line)
            if len(lists) == 3:
                board.sim.set_wifi(last)
        return console(line)

    monkeypatch.setattr(board.sim, "console", answer)
    capsys.readouterr()
    assert _wifi(monkeypatch, board, "jump", "Shauns iPhone") == code
    shown = capsys.readouterr()
    assert said in shown.out + shown.err and len(lists) >= 3
    assert "password1" not in shown.out + shown.err
    assert [n["ssid"] for n in json.loads(console("wifi list").removeprefix("@wifi "))["networks"]] == ["Home", "Shauns iPhone"]


def test_wifi_command_says_when_a_name_is_wrong(make_sim, monkeypatch, capsys):
    board = _Board(make_sim("ws://127.0.0.1:9/gadget"))
    assert _wifi(monkeypatch, board, "add", "Shaun's iPhone", password="password1") == 0
    assert "curly apostrophe" in capsys.readouterr().out
    assert _wifi(monkeypatch, board, "move", "Shaun\u2019s iPhone", "1") == 1
    assert "no saved network" in capsys.readouterr().err
    assert _wifi(monkeypatch, board, "move", "Shaun's iPhone", "9") == 1
    assert "position must be 1..1" in capsys.readouterr().err
    # A name with "usage" in it isn't old firmware.
    assert _wifi(monkeypatch, board, "forget", "Sausage") == 1
    assert "no saved network Sausage" in capsys.readouterr().err
    # A neighbour chose this name; the terminal must not act on it.
    assert board.sim.console("wifi hex add 1b5b324a") == "@ok wifi add"
    assert _wifi(monkeypatch, board, "list") == 0
    out = capsys.readouterr().out
    assert "?[2J" in out and "\x1b" not in out
