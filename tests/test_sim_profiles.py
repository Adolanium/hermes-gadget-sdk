import json

import pytest

from hermes_gadget.sim.runner import BOARDS


def test_412_round_simulator_profile_matches_the_watcher_screen():
    board = BOARDS["sim-412x412-round"]
    assert (board.width, board.height) == (412, 412)
    assert board.round
    assert board.touch
    assert board.mic
    assert board.speaker
    assert not board.scroll_buttons


def test_wifi_state_reaches_the_console_and_the_settings_menu(make_sim):
    sim = make_sim("ws://127.0.0.1:9/gadget")
    names = ["Home", "Shaun\u2019s iPhone"] + [f"Network number {n} of the list" for n in range(3)]
    for name in names:  # five long records: more than fits the smallest storage buffer
        assert sim.console(f'wifi add "{name}" "a password of thirty characters"') == "@ok wifi add"
    before = sim.rgb888()
    with pytest.raises(ValueError):
        sim.set_wifi([])
    sim.set_wifi({"current": "Home", "seen": {"Home": -52, names[1]: -61}, "passed_over": [names[2]]})
    listed = json.loads(sim.console("wifi list").removeprefix("@wifi "))
    assert [n["ssid"] for n in listed["networks"]] == names
    assert [n["state"] for n in listed["networks"]] == ["connected", "in_range", "passed_over", "away", "away"]
    assert listed["networks"][1]["rssi"] == -61
    assert "thirty" not in json.dumps(listed)
    assert sim.console("settings").startswith("@ok")
    sim.step()
    assert sim.device.screen() == "settings" and sim.rgb888() != before
