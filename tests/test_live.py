"""Live voice (plugin/live.py): the settings, the conversation with a stand-in voice service, and what
happens when that service fails. The device is the simulator, Hermes's side is its real adapter base."""
from __future__ import annotations

import asyncio
import json
import time
from types import SimpleNamespace

import pytest
from conftest import requires_hermes, requires_sim
from fakes.fake_live import FakeLive, tone
from hermes_fixtures import _paired_sim
from hermes_gadget_plugin import audio, live

SPEECH = tone(700)


# --- settings and helpers (no Hermes needed) ----------------------------------------------------------


def test_off_unless_configured():
    secret = {"OPENAI_API_KEY": "k", "OTHER": "o"}.get
    assert [live.parse(raw, secret) for raw in (None, False, "", {"enabled": False})] == [None] * 4
    config = live.parse({}, secret)
    assert (config.provider, config.model, config.api_key, config.idle_s) == ("openai", live.DEFAULT_MODEL, "k", 60.0)
    config = live.parse({"api_key_env": "OTHER", "devices": ["Kitchen "], "voice": "marin", "idle_timeout_s": 20,
                         "url": "ws://127.0.0.1:1/x"}, secret)
    assert (config.api_key, config.devices, config.voice, config.idle_s, config.url) == (
        "o", {"kitchen"}, "marin", 20.0, "ws://127.0.0.1:1/x")
    assert "'k'" not in repr(live.parse(True, secret))  # the key stays out of logs


@pytest.mark.parametrize("raw, says", [
    ("openai", "must be a mapping"), ({"provider": "acme"}, "'acme' is not known"),
    ({"devices": {"a": 1}}, "must be a list"), ({"idle_timeout_s": "soon"}, "number of seconds"),
    ({"idle_timeout_s": 1}, "between 5 and 600"),
])
def test_a_bad_setting_says_what_is_wrong(raw, says):
    with pytest.raises(ValueError, match=says):
        live.parse(raw, lambda name: "k")


def test_long_answers_are_cut_where_a_sentence_ends():
    text = "One sentence here. " * 200
    parts = live.split_result(text)
    assert len(parts) == 3 and all(len(p) <= live.MAX_RESULT_CHARS and p.endswith("here.") for p in parts)
    assert " ".join(parts) == text.strip()
    assert live.split_result("x" * 100_000)[-1] and len(live.split_result("x" * 100_000)) == live.MAX_RESULT_PARTS
    assert live.split_result("  ") == []


def test_a_request_carries_what_hermes_has_not_heard():
    assert live.request_text("Add milk", []) == "Add milk"
    text = live.request_text("Add it", [("user", "We need milk"), ("assistant", "Shall I note it?")])
    assert text.startswith("Add it\n\n[") and "User: We need milk\nVoice assistant: Shall I note it?" in text


def test_rms():
    assert audio.rms(b"") == 0 and audio.rms(bytes(100)) == 0
    assert 5000 < audio.rms(tone(100)) < 6500


# --- a device talking -----------------------------------------------------------------------------------


@pytest.fixture
def voice(gadget, make_sim, monkeypatch, tmp_path):
    """``voice(script, reply=...)``: a paired simulator whose recordings go to a fake live service."""
    import tools.tts_tool as tts_tool

    monkeypatch.setattr(live, "REPLY_END_S", 0.5)
    monkeypatch.setattr(live, "NO_REPLY_S", 1.5)
    monkeypatch.setattr(live, "SETTLE_S", 0.2)
    spoken = []

    def tts(text, output_path=None, **kw):
        spoken.append(text)
        path = tmp_path / f"spoken-{len(spoken)}.wav"
        path.write_bytes(audio.wav_bytes(b"\x10\x00" * 1600, 16000))
        return json.dumps({"success": True, "file_path": str(path)})

    monkeypatch.setattr(tts_tool, "text_to_speech_tool", tts)
    servers = []

    def make(script, *, key="test-key", idle_s=60.0, devices=()):
        server = FakeLive(script)
        url = gadget.run(server.start())
        servers.append(server)
        gadget.adapter._live_config = live.Config(api_key=key, url=url, idle_s=idle_s, devices=frozenset(devices))
        sim = _paired_sim(gadget, make_sim)
        device = sim.status()["device_id"]
        return SimpleNamespace(sim=sim, server=server, spoken=spoken, device=device,
                               conversation=lambda: gadget.adapter._live.get(device),
                               got=lambda kind: [m for m in sim.received if m.get("type") == kind])

    yield make
    for server in servers:
        gadget.run(server.stop())
        assert server.failed == []


def _of_hermes(gadget):
    """Events that reached Hermes, without the pairing trigger."""
    return [e for e in gadget.events if e.text != "/status"]


def _ends(v):
    return [m["outcome"] for m in v.got("turn.end") if m.get("turn")]


live_test = pytest.mark.usefixtures("registered_platform")


@requires_hermes
@requires_sim
@live_test
def test_the_model_answers_small_talk_by_itself(gadget, voice):
    async def script(s):
        await s.heard()
        await s.transcript("Good morning")
        await s.say("Good morning!", 400)
        await s.say("Slept well?", 200)

    v = voice(script)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: _ends(v) == ["success"], timeout=10)
    session = v.server.sessions[0]
    assert session.start["model"] == live.DEFAULT_MODEL and session.start["delegation"] == {"type": "client"}
    assert audio.rms(bytes(session.audio)) > 1000  # what the user said arrived
    assert v.got("transcript")[-1]["text"] == "Good morning"
    assert v.got("reply")[-1]["text"] == "Good morning! Slept well?"
    assert len(v.got("audio.start")) == 1  # one stream, no gaps
    assert v.sim.wait_for(lambda: v.got("audio.end"), timeout=5)
    turn = v.got("turn.start")[-1]["turn"]
    assert v.got("audio.start")[0]["turn"] == v.got("reply")[-1]["turn"] == turn
    assert _of_hermes(gadget) == [] and v.spoken == []


@requires_hermes
@requires_sim
@live_test
def test_hermes_answers_a_request_and_the_model_says_it(gadget, voice):
    async def script(s):
        await s.heard()
        await s.transcript("We are out of milk")
        await s.say("Shall I note it?")
        await s.heard()
        await s.transcript("Yes add it to the list")
        await s.ask("d7")
        await s.say("One moment.")
        result = await s.result()
        assert (result["delegation_id"], result["content"]) == ("d7", "Added milk.")
        await s.say("Milk is on the list.")

    async def reply(event):
        await asyncio.sleep(1.0)  # longer than REPLY_END_S: the turn stays open while Hermes works
        return "**Added** milk."

    gadget.reply = reply
    v = voice(script)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: len(_ends(v)) == 1, timeout=10)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: len(_ends(v)) == 2, timeout=15)
    event, = _of_hermes(gadget)
    assert event.text.startswith("Yes add it to the list\n") and "User: We are out of milk" in event.text
    assert _ends(v) == ["success", "success"] and len(v.got("turn.start")) == 2
    assert "Added" in v.got("reply")[-1]["text"]  # the screen keeps Hermes's own answer
    assert v.spoken == []  # Hermes's text-to-speech stays silent
    assert len(v.server.sessions) == 1  # the same session went on
    assert gadget.adapter._live_asks == {} and v.device not in gadget.adapter._turns


@requires_hermes
@requires_sim
@live_test
@pytest.mark.parametrize("how", ["refused", "lost", "silent"])
def test_without_the_service_the_recording_goes_the_ordinary_way(gadget, voice, how):
    async def script(s):
        await s.heard()
        if how == "lost":
            await s.ws.close()
        else:
            await s.transcript("Hello")

    gadget.reply = lambda e: "From Hermes"
    v = voice(script, key="wrong" if how == "refused" else "test-key")
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: v.got("reply") and _ends(v)[-1:] == ["success"], timeout=12)
    event, = _of_hermes(gadget)
    assert event.media_types == ["audio/wav"] and v.got("reply")[-1]["text"] == "From Hermes"
    assert v.spoken == ["From Hermes"]
    notices = [m["text"] for m in v.got("notice") if "Live voice" in m["text"]]
    assert len(notices) == (how == "refused")
    if how == "refused":  # and it is not asked again at once
        v.sim.wait_screen("ready", "reply", timeout=5)
        v.sim.speak_pcm(SPEECH)
        assert v.sim.wait_for(lambda: len(_of_hermes(gadget)) == 2, timeout=10)
        assert v.server.refused == 1
        assert len([m for m in v.got("notice") if "Live voice" in m["text"]]) == 1


@requires_hermes
@requires_sim
@live_test
def test_hermes_speaks_its_answer_when_the_voice_is_lost_meanwhile(gadget, voice):
    async def script(s):
        await s.heard()
        await s.transcript("What is on today")
        await s.ask()
        await asyncio.sleep(0.6)
        await s.ws.close()

    async def reply(event):
        await asyncio.sleep(1.5)
        return "Two meetings."

    gadget.reply = reply
    v = voice(script)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: v.spoken == ["Two meetings."], timeout=12)
    assert v.got("reply")[-1]["text"] == "Two meetings." and _ends(v) == ["success"]


@requires_hermes
@requires_sim
@live_test
def test_cancel_stops_the_voice_and_hermes(gadget, voice):
    async def script(s):
        await s.heard()
        await s.transcript("Write a long report")
        await s.ask()
        await asyncio.sleep(1.5)
        await s.say("Still talking")  # late speech after CANCEL is not played
        await s.heard()
        await s.transcript("Hi")
        await s.say("Hi again")

    async def reply(event):
        if event.text == "/stop":
            return None
        await asyncio.sleep(30)

    gadget.reply = reply
    v = voice(script)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: len(_of_hermes(gadget)) == 1, timeout=10)
    v.sim.tap("cancel")
    assert v.sim.wait_for(lambda: _ends(v) == ["cancelled"], timeout=5)
    assert v.sim.wait_for(lambda: [e.text for e in _of_hermes(gadget)][-1] == "/stop", timeout=5)
    v.sim.run_for(1.8)
    assert v.got("audio.start") == []
    assert any(m["type"] == "session.instructions.append" for m in v.server.sessions[0].messages)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: _ends(v) == ["cancelled", "success"], timeout=10)
    assert v.got("reply")[-1]["text"] == "Hi again"


@requires_hermes
@requires_sim
@live_test
def test_the_model_asks_what_hermes_wants_to_know(gadget, voice, monkeypatch):
    from tools import clarify_gateway

    async def script(s):
        await s.heard()
        await s.transcript("Book a table")
        await s.ask("d1")
        question = (await s.result())["content"]
        assert "For how many?" in question
        await s.say("For how many?")
        await s.heard()
        await s.transcript("Four")
        await s.ask("d2")
        assert await s.result() | {"event_id": 0} == {"type": "session.commentary.append", "event_id": 0,
                                                      "delegation_id": "d2", "content": "Booked for Four."}
        await s.say("Done.")

    waiting = []
    monkeypatch.setattr(clarify_gateway, "get_pending_for_session", lambda *a, **kw: waiting and waiting[0])

    async def reply(event):
        if waiting:  # the answer, taken by the turn that waits for it
            waiting.pop().set_result(event.text)
            return None
        waiting.append(asyncio.get_running_loop().create_future())
        answer = waiting[0]
        await gadget.adapter.send_clarify(chat_id=event.source.chat_id, question="For how many?", choices=None,
                                          clarify_id="c", session_key="sk")
        return f"Booked for {await answer}."

    gadget.reply = reply
    v = voice(script)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: len(_ends(v)) == 1, timeout=10)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: len(_ends(v)) == 2, timeout=10)
    assert v.got("reply")[-1]["text"] == "Booked for Four."
    assert v.spoken == [] and gadget.adapter._live_asks == {} and v.device not in gadget.adapter._turns


@requires_hermes
@requires_sim
@live_test
def test_an_idle_session_closes_and_the_next_one_knows_what_was_said(gadget, voice):
    async def script(s):
        await s.heard()
        await s.transcript("My name is Sam")
        await s.say("Hello Sam")

    v = voice(script, idle_s=0.5)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: len(_ends(v)) == 1, timeout=10)
    assert v.sim.wait_for(lambda: v.conversation() and not v.conversation().connected, timeout=5)
    assert v.sim.wait_for(lambda: v.server.sessions[0].messages[-1]["type"] == "session.close", timeout=5)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: len(_ends(v)) == 2, timeout=10)
    assert [(m["role"], m["content"][0]["text"]) for m in v.server.sessions[1].start["input"]] == [
        ("user", "My name is Sam"), ("assistant", "Hello Sam")]
    v.sim.console("new")  # nothing to rely on: the adapter's own hook, as for a held CANCEL
    session = gadget.adapter.hub.get(v.device)
    gadget.run(gadget.adapter.on_new_session(session))
    assert v.conversation() is None


@requires_hermes
@requires_sim
@live_test
def test_who_never_reaches_the_service(gadget, voice):
    async def script(s):
        await s.heard()

    v = voice(script, devices={"another gadget"})
    session = gadget.adapter.hub.get(v.device)
    allowed = gadget.adapter._live_allowed
    assert allowed(session) is False
    config = gadget.adapter._live_config
    gadget.adapter._live_config = live.Config(api_key="k", url=config.url, devices=frozenset({v.device}))
    assert allowed(session) is True
    gadget.adapter._auto_tts_disabled_chats.add(v.device)  # "/voice off"
    assert allowed(session) is False
    gadget.adapter._auto_tts_disabled_chats.clear()
    gadget.adapter._interpreting[v.device] = object()
    assert allowed(session) is False
    gadget.adapter._interpreting.clear()
    session.paired = False
    assert allowed(session) is False
    session.paired = True
    gadget.adapter._live_config = config
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: len(_of_hermes(gadget)) == 1, timeout=10)
    assert v.server.sessions == []


@requires_hermes
@requires_sim
@live_test
def test_typing_stops_the_voice_and_hermes_answers(gadget, voice):
    async def script(s):
        await s.heard()
        await s.transcript("Tell me a story")
        for _ in range(20):
            await s.say("Once upon a time", 300)
            await asyncio.sleep(0.25)

    v = voice(script)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: v.got("audio.start"), timeout=10)
    v.sim.type_text("stop it")
    assert v.sim.wait_for(lambda: v.got("reply") and v.got("reply")[-1]["text"] == "echo: stop it", timeout=5)
    streams = len(v.got("audio.start"))
    v.sim.run_for(1.0)
    assert len(v.got("audio.start")) == streams and v.got("reply")[-1]["text"] == "echo: stop it"
    assert _ends(v)[0] == "cancelled"


@requires_hermes
@requires_sim
@live_test
def test_leaving_ends_the_session(gadget, voice):
    async def script(s):
        await s.heard()

    v = voice(script)
    v.sim.speak_pcm(SPEECH)
    assert v.sim.wait_for(lambda: v.server.sessions, timeout=10)
    v.sim.close()
    deadline = time.monotonic() + 10
    while v.conversation() is not None and time.monotonic() < deadline:
        time.sleep(0.05)
    assert v.conversation() is None
    while not v.server.sessions[0].messages and time.monotonic() < deadline:
        time.sleep(0.05)
    assert v.server.sessions[0].messages[-1]["type"] == "session.close"
