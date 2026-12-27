"""How long each stage of a turn took: plugin/timing.py, the hub's marks and `hermes gadget timing`."""

from __future__ import annotations

import logging
import re
from types import SimpleNamespace

import pytest

from conftest import requires_sim
from hermes_gadget_plugin import cli, hub as hubmod, status, timing


class Clock:
    now = 100.0

    def __call__(self):
        return self.now


@pytest.fixture
def timed():
    clock = Clock()
    return timing.TurnTimer(clock), clock


def test_stages_count_from_the_end_of_the_recording(timed):
    timer, clock = timed
    timer.request("voice", spoke=2.0, upload=2.3)
    clock.now += 0.1
    timer.started("s:a1")
    clock.now += 0.9
    timer.mark("transcript")
    clock.now += 1
    timer.mark("first_text", "s:a1")
    clock.now += 0.5
    timer.mark("first_text", "s:a1")  # only the first counts
    timer.mark("first_audio", "s:a1")
    clock.now += 2.5
    done = timer.ended("s:a1", "success")
    assert done == {"kind": "voice", "spoke": 2.0, "upload": 0.3, "transcript": 1.0, "first_text": 2.0,
                    "first_audio": 2.5, "total": 5.0, "outcome": "success"}
    assert timing.line(done) == ("voice turn (success): recording 2.00 s, upload lag 0.30 s, transcript 1.00 s, "
                                 "first text 2.00 s, first audio 2.50 s, done 5.00 s")
    assert timer.summary() == {"turns": [done]}
    assert timer.ended("s:a1", "success") is None  # once


def test_the_turn_before_does_not_count_for_the_new_one(timed):
    timer, clock = timed
    timer.request("voice", spoke=1.0, upload=1.0)
    timer.started("old")
    timer.request("text")  # said while the old turn still answers
    timer.mark("first_text", "old")
    assert timer.ended("old", "cancelled") is None
    timer.started("new")
    timer.mark("first_audio", "old")
    clock.now += 1
    timer.mark("first_text", "new")
    assert timer.ended("new", "success") == {"kind": "text", "first_text": 1.0, "total": 1.0, "outcome": "success"}


def test_a_turn_nobody_asked_for_is_not_timed(timed):
    timer, _ = timed
    timer.started("cron")
    timer.mark("first_text", "cron")
    assert timer.ended("cron", "success") is None and timer.summary() is None
    timer.request("text")
    timer.drop()
    timer.started("t")
    assert timer.ended("t", "success") is None


def test_a_resent_recording_has_no_upload_lag(timed):
    timer, _ = timed
    timer.request("voice", spoke=3.0)
    timer.started("t")
    assert "upload" not in timer.ended("t", "success")


def test_medians_leave_out_turns_that_did_not_finish():
    turns = [{"kind": "voice", "first_text": v, "total": 2 * v, "outcome": o}
             for v, o in ((1.0, "success"), (3.0, "success"), (90.0, "cancelled"))]
    assert timing.medians(turns) == {"first_text": 2.0, "total": 4.0}
    lines = timing.table(turns).splitlines()
    assert lines[0].split()[0] == "turn" and re.split(r"\s{2,}", lines[-1])[0] == "median"
    assert len(lines) == 5
    assert "median" not in timing.table(turns[2:])


@requires_sim
def test_a_turn_is_timed_and_logged_end_to_end(devserver, make_sim, caplog):
    hub, _brain, url = devserver()
    sim = make_sim(url)
    assert sim.wait_screen("ready", timeout=10)
    session = hub.get(sim.status()["device_id"])
    with caplog.at_level(logging.INFO, logger=hubmod.log.name):
        sim.type_text("hello")
        assert sim.wait_for(lambda: any("text turn (success): first text" in r.getMessage() for r in caplog.records),
                            timeout=10)
    turn = session.timer.turns[-1]
    assert turn["kind"] == "text" and turn["outcome"] == "success"
    assert 0 < turn["first_text"] <= turn["total"]
    assert "hello" not in timing.line(turn)


def _cli(monkeypatch, tmp_path, devices, device=None):
    store = SimpleNamespace(path=tmp_path / "devices.json")
    monkeypatch.setattr(cli, "_store", lambda: store)
    monkeypatch.setattr(cli, "_match", lambda _store, ref: ref)
    if devices is not None:
        status.write(tmp_path, devices)
    cli._cmd_timing(SimpleNamespace(device=device))


def test_the_command_prints_each_gadget(monkeypatch, tmp_path, capsys):
    turn = {"kind": "voice", "spoke": 2.1, "first_audio": 3.4, "total": 6.0, "outcome": "success"}
    _cli(monkeypatch, tmp_path, {"hg-1": {"name": "Kitchen", "timing": {"turns": [turn]}},
                                 "hg-2": {"name": "Desk", "timing": None}})
    out = capsys.readouterr().out
    assert "Kitchen (hg-1)" in out and "3.40" in out and "median" in out
    assert "Desk (hg-2)\nNo turns since it connected." in out


def test_the_command_says_why_there_is_nothing(monkeypatch, tmp_path):
    with pytest.raises(SystemExit, match="gateway isn't running"):
        _cli(monkeypatch, tmp_path, None)
    with pytest.raises(SystemExit, match="No gadget is connected"):
        _cli(monkeypatch, tmp_path, {})
    with pytest.raises(SystemExit, match="isn't connected right now"):
        _cli(monkeypatch, tmp_path, {"hg-1": {}}, device="hg-2")
