"""Full end-to-end: a real ``hermes gateway run`` with the gadget plugin
installed, a simulated device, and a fake OpenAI-compatible server standing in
for the model, speech-to-text and text-to-speech.

Opt-in (spawns processes, ~1 minute):
    HERMES_GADGET_E2E=1 pytest tests/test_gateway_e2e.py
Needs a Hermes Agent checkout with a working virtualenv (HERMES_AGENT_DIR,
default ../hermes-agent; the gateway runs with <dir>/.venv's Python).
"""

from __future__ import annotations

import math
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

import pytest

from conftest import REPO, requires_sim
from hermes_fixtures import _select_next_profile

AGENT_DIR = Path(os.environ.get("HERMES_AGENT_DIR", REPO.parent / "hermes-agent"))
VENV_PY = AGENT_DIR / ".venv" / ("Scripts/python.exe" if sys.platform == "win32" else "bin/python")

pytestmark = [
    requires_sim,
    pytest.mark.skipif(os.environ.get("HERMES_GADGET_E2E") != "1", reason="set HERMES_GADGET_E2E=1 to run"),
    pytest.mark.skipif(not VENV_PY.exists(), reason=f"no Hermes virtualenv at {VENV_PY}"),
]

CONFIG = """\
model:
  provider: custom
  default: fake-gadget-model
  base_url: http://127.0.0.1:{api}/v1
  api_key: test-key
platforms:
  gadget:
    enabled: true
    extra:
      host: 127.0.0.1
      port: {gadget}
      unauthorized_dm_behavior: pair
plugins:
  enabled: [gadget]
streaming:
  enabled: true   # stream reply text to messaging platforms (the device) as it is generated
stt:
  enabled: true
  provider: openai
  openai: {{api_key: test-key, base_url: "http://127.0.0.1:{api}/v1", model: whisper-1}}
tts:
  provider: openai
  openai: {{api_key: test-key, base_url: "http://127.0.0.1:{api}/v1", model: tts-1, voice: alloy}}
"""


def _free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _hermes(home: Path, *args: str, **kw) -> subprocess.CompletedProcess:
    env = {**os.environ, "HERMES_HOME": str(home), "PYTHONUTF8": "1"}
    return subprocess.run([str(VENV_PY), "-m", "hermes_cli.main", *args], cwd=AGENT_DIR, env=env,
                          capture_output=True, text=True, timeout=180, **kw)


@pytest.fixture
def gateway(tmp_path, request):
    from fakes import fake_openai

    live = getattr(request, "param", "")  # the url of a live voice service, for the test that uses one
    if live:
        live = request.getfixturevalue(live)

    api_server, api_port = fake_openai.start(0)
    gadget_port = _free_port()
    home = tmp_path / "hermes-home"
    (home / "plugins").mkdir(parents=True)
    shutil.copytree(REPO / "plugin", home / "plugins" / "gadget", ignore=shutil.ignore_patterns("__pycache__"))
    config = CONFIG.format(api=api_port, gadget=gadget_port)
    if live:
        config = config.replace("      unauthorized_dm_behavior: pair\n",
                                "      unauthorized_dm_behavior: pair\n"
                                f"      live: {{api_key_env: GADGET_TEST_LIVE_KEY, url: \"{live}\"}}\n")
        (home / ".env").write_text("GADGET_TEST_LIVE_KEY=test-key\n", encoding="utf-8")
    (home / "config.yaml").write_text(config, encoding="utf-8")
    env = {**os.environ, "HERMES_HOME": str(home), "PYTHONUTF8": "1"}
    log = open(tmp_path / "gateway.out", "w", encoding="utf-8")
    proc = subprocess.Popen([str(VENV_PY), "-m", "hermes_cli.main", "gateway", "run"], cwd=AGENT_DIR, env=env,
                            stdout=log, stderr=subprocess.STDOUT)
    deadline = time.monotonic() + 120
    url = f"ws://127.0.0.1:{gadget_port}/gadget"
    while time.monotonic() < deadline:
        with socket.socket() as s:
            if s.connect_ex(("127.0.0.1", gadget_port)) == 0:
                break
        if proc.poll() is not None:
            pytest.fail(f"gateway exited: {(tmp_path / 'gateway.out').read_text(errors='replace')[-3000:]}")
        time.sleep(0.5)
    else:
        pytest.fail("gateway did not open the gadget port")
    yield {"url": url, "home": home, "api": fake_openai.Handler.requests_log}
    proc.terminate()
    try:
        proc.wait(timeout=30)
    except subprocess.TimeoutExpired:
        proc.kill()
    log.close()
    api_server.shutdown()


def test_device_pairs_talks_and_is_driven_by_the_agent(gateway, make_sim):
    sim = make_sim(gateway["url"], name="E2E Gadget")

    # Pairing goes through Hermes's own DM pairing codes.
    assert sim.wait_for(lambda: sim.status().get("pairing_code"), timeout=60)
    code = sim.status()["pairing_code"]
    approved = _hermes(gateway["home"], "pairing", "approve", "gadget", code)
    assert approved.returncode == 0, approved.stdout + approved.stderr
    assert sim.wait_screen("ready", timeout=30)

    # Text in, model reply out, streamed as it is generated.
    sim.received.clear()
    sim.type_text("hello hermes")
    assert sim.wait_for(lambda: "You said: hello hermes" in (sim.last_received("reply") or {}).get("text", ""),
                        timeout=90)
    assert sim.last_received("reply.delta") is not None, [m["type"] for m in sim.received]
    assert sim.wait_for(lambda: sim.last_received("turn.end") is not None, timeout=30)

    # Voice in: Hermes STT -> model -> reply spoken through Hermes TTS.
    sim.received.clear()
    pcm = b"".join(struct.pack("<h", int(7000 * math.sin(2 * math.pi * 300 * i / 16000))) for i in range(16000))
    sim.speak_pcm(pcm)
    assert sim.wait_for(lambda: sim.last_received("turn.end") is not None, timeout=90)
    assert sim.last_received("transcript")["text"] == "what is on my screen"
    assert "what is on my screen" in sim.last_received("reply")["text"]
    assert sim.last_received("audio.start") is not None

    # The agent drives the device through the gadget tools.
    sim.received.clear()
    sim.type_text("put a note on my screen")
    assert sim.wait_for(lambda: sim.last_received("display") is not None, timeout=90)
    assert sim.last_received("display")["body"] == "Hello from Hermes"
    sim.tap("cancel")
    sim.received.clear()
    sim.type_text("turn the led on")
    assert sim.wait_for(lambda: sim.peripherals.led == "green", timeout=90)
    assert sim.wait_for(lambda: sim.last_received("turn.end") is not None, timeout=60)

    # Holding CANCEL starts a new Hermes session; the hold was the confirmation, so the
    # gateway's "Confirm /new" is answered by the plugin and the reset reply arrives.
    sim.received.clear()
    sim.console("new-session")
    assert sim.wait_for(lambda: sim.last_received("reply") is not None, timeout=60), sim.received
    assert "Confirm" not in sim.last_received("reply")["text"]
    assert sim.last_received("prompt") is None

    # A typed /new asks on the device instead, and TALK answers yes.
    sim.run_for(1.0)
    sim.received.clear()
    sim.type_text("/new")
    assert sim.wait_screen("prompt", timeout=60), sim.received
    assert "/new" in sim.last_received("prompt")["title"]
    sim.run_for(0.7)
    sim.tap("talk")
    assert sim.wait_for(lambda: sim.last_received("reply") is not None, timeout=60), sim.received
    assert sim.device.screen() != "prompt"
    paths = [r["path"] for r in gateway["api"]]
    assert any(p.endswith("/audio/transcriptions") for p in paths)
    assert any(p.endswith("/audio/speech") for p in paths)


def test_a_gadget_interprets_between_two_languages_without_the_agent(gateway, make_sim):
    from fakes import fake_openai

    sim = make_sim(gateway["url"], name="Interpreter")
    assert sim.wait_for(lambda: sim.status().get("pairing_code"), timeout=60)
    approved = _hermes(gateway["home"], "pairing", "approve", "gadget", sim.status()["pairing_code"])
    assert approved.returncode == 0, approved.stdout + approved.stderr
    assert sim.wait_screen("ready", timeout=30)
    device_id = sim.status()["device_id"]
    api = gateway["api"]

    def chats():
        return [r for r in api if r["path"].endswith("/chat/completions")]

    def turn_ends():
        return sum(1 for m in sim.received if m.get("type") == "turn.end")

    # Something in the device's own conversation, to look for later.
    sim.type_text("remember the word pineapple")
    assert sim.wait_for(lambda: "pineapple" in (sim.last_received("reply") or {}).get("text", ""), timeout=90)
    assert sim.wait_for(lambda: sim.last_received("turn.end") is not None, timeout=30)
    assert sim.wait_screen("ready", timeout=60)

    started = _hermes(gateway["home"], "gadget", "interpret", device_id, "es", "en")
    assert started.returncode == 0 and "ES > EN" in started.stdout, started.stdout + started.stderr
    assert sim.wait_for(lambda: sim.status().get("interpret") == "ES > EN", timeout=10)

    pcm = b"".join(struct.pack("<h", int(7000 * math.sin(2 * math.pi * 300 * i / 16000))) for i in range(16000))
    fake_openai.SPEAKERS.update(fake_openai.TRANSCRIPTS)  # two people, told apart by the language asked for
    try:
        # The Spanish speaker: transcribed in Spanish although this Hermes fixes English by default
        # (stt.language), answered with the English translation, spoken.
        sim.run_for(1.0)
        del api[:]
        sim.received.clear()
        sim.speak_pcm(pcm)
        assert sim.wait_for(lambda: turn_ends() == 1, timeout=120), sim.received
        assert sim.last_received("reply")["text"] == "Where is the station?"
        assert sim.last_received("transcript")["text"] == "donde esta la estacion"
        assert sim.last_received("audio.start") is not None
        assert sim.status().get("interpret") == "EN > ES"
        assert sim.wait_screen("ready", timeout=60)

        # The gadget changed hands: the same sound is now the English speaker's.
        sim.speak_pcm(pcm)
        assert sim.wait_for(lambda: turn_ends() == 2, timeout=120), sim.received
        assert sim.last_received("reply")["text"] == "Siga recto y gire a la izquierda."
        assert sim.last_received("transcript")["text"] == "go straight and turn left"
        assert sim.status().get("interpret") == "ES > EN"
        assert sim.wait_screen("ready", timeout=60)
    finally:
        fake_openai.SPEAKERS.clear()
    assert [r["language"] for r in api if r["path"].endswith("/audio/transcriptions")] == ["es", "en"]

    # Words that make the agent call a tool in a conversation are only text to translate here.
    sim.type_text("put a note on my screen")
    assert sim.wait_for(lambda: turn_ends() == 3, timeout=120), sim.received
    assert "no translation for" in sim.last_received("reply")["text"]
    assert sim.last_received("display") is None and sim.last_received("prompt") is None
    # The model was called once per utterance and for nothing else (no session title, no memory
    # review): each call was the interpreter's request, with no tools and none of the conversation.
    assert len(chats()) == 3, chats()
    for request in chats():
        assert request["interpreter"] and request["tools"] == [], request
        assert "pineapple" not in request["history"]

    # Holding CANCEL leaves the mode; the device's conversation is as it was, without the translations.
    assert sim.wait_screen("ready", timeout=60)
    sim.console("new-session")
    assert sim.wait_for(lambda: "interpret" not in sim.status(), timeout=30)
    assert sim.wait_screen("ready", timeout=30)
    del api[:]
    sim.received.clear()
    sim.type_text("hello again")
    assert sim.wait_for(lambda: "You said: hello again" in (sim.last_received("reply") or {}).get("text", ""),
                        timeout=90)
    answered = [r for r in chats() if "hello again" in r["user"]]
    assert answered and not answered[-1]["interpreter"]
    assert "pineapple" in answered[-1]["history"]
    assert "estacion" not in answered[-1]["history"] and "note on my screen" not in answered[-1]["history"]
    stopped = _hermes(gateway["home"], "gadget", "interpret", device_id, "off")
    assert stopped.returncode == 0 and "was not interpreting" in stopped.stdout, stopped.stdout + stopped.stderr


# A second profile beside the default one: its own model name, its gadget listener off
# and the plugin on, as docs/hermes-integration.md asks of every profile a gadget may use.
OPS_CONFIG = """\
model:
  provider: custom
  default: fake-ops-model
  base_url: http://127.0.0.1:{api}/v1
  api_key: test-key
platforms:
  gadget:
    enabled: false
plugins:
  enabled: [gadget]
tts:
  provider: openai
  openai: {{api_key: test-key, base_url: "http://127.0.0.1:{api}/v1", model: tts-1, voice: alloy}}
"""


# A device key known in advance, so its id can be an admin in the config before the gateway starts.
ADMIN_KEY = bytes(range(101, 133))
ADMIN_DEVICE = "hg-" + __import__("hashlib").sha256(ADMIN_KEY).hexdigest()[:16]


def _face(profile: str) -> bytes:
    """A one-colour face file, different for each profile."""
    from hermes_gadget_plugin.face import FACE_BYTES

    anchors = struct.pack("<10h", 607, 293, 262, 620, 801, 107, 396, 508, 586, 649)
    return bytes([0xAA if profile == "default" else 0x55]) * (FACE_BYTES - 20) + anchors


@pytest.fixture
def two_profile_gateway(tmp_path, request):
    """A multiplexed gateway serving "default" and "ops", each with its own model name and face."""
    from fakes import fake_openai
    from hermes_gadget_plugin.face import FACE_FILE

    api_server, api_port = fake_openai.start(0)
    request.addfinalizer(api_server.shutdown)  # released even if a later setup step fails
    gadget_port = _free_port()
    home = tmp_path / "hermes-home"
    ops = home / "profiles" / "ops"
    for where in (home, ops):
        shutil.copytree(REPO / "plugin", where / "plugins" / "gadget", ignore=shutil.ignore_patterns("__pycache__"))
    config = CONFIG.format(api=api_port, gadget=gadget_port).replace(
        "      unauthorized_dm_behavior: pair\n", "      unauthorized_dm_behavior: pair\n      profiles: all\n"
        + (f"      allow_admin_from: [{ADMIN_DEVICE}]\n" if getattr(request, "param", None) == "admin" else ""))
    (home / "config.yaml").write_text(config + "gateway:\n  multiplex_profiles: true\n", encoding="utf-8")
    (ops / "config.yaml").write_text(OPS_CONFIG.format(api=api_port), encoding="utf-8")
    (home / FACE_FILE).write_bytes(_face("default"))
    (ops / FACE_FILE).write_bytes(_face("ops"))
    env = {**os.environ, "HERMES_HOME": str(home), "PYTHONUTF8": "1"}
    log = open(tmp_path / "gateway.out", "w", encoding="utf-8")
    request.addfinalizer(log.close)
    proc = subprocess.Popen([str(VENV_PY), "-m", "hermes_cli.main", "gateway", "run"], cwd=AGENT_DIR, env=env,
                            stdout=log, stderr=subprocess.STDOUT)
    try:  # stop the gateway even when startup fails, so nothing outlives the test
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline:
            with socket.socket() as s:
                if s.connect_ex(("127.0.0.1", gadget_port)) == 0:
                    break
            if proc.poll() is not None:
                pytest.fail(f"gateway exited: {(tmp_path / 'gateway.out').read_text(errors='replace')[-3000:]}")
            time.sleep(0.5)
        else:
            pytest.fail("gateway did not open the gadget port")
        yield {"url": f"ws://127.0.0.1:{gadget_port}/gadget", "home": home, "api": fake_openai.Handler.requests_log}
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()


# The device's own chat is marked with the picked profile, which Hermes versions with native session
# admission accept only through validate_native_profile_route (NousResearch/hermes-agent#147690).
def test_a_device_switches_to_a_second_profile_and_that_profile_answers(two_profile_gateway, make_sim):
    from hermes_gadget_plugin.face import ProfileFace

    gateway = two_profile_gateway
    sim = make_sim(gateway["url"], name="E2E Gadget")
    digest = {p: ProfileFace.of(_face(p)).hash for p in ("default", "ops")}
    faces = lambda: [m for m in sim.received if m["type"] == "face"]  # noqa: E731
    chats = lambda: [r for r in gateway["api"] if r["path"].endswith("/chat/completions")]  # noqa: E731
    spoken = lambda: [r for r in gateway["api"] if r["path"].endswith("/audio/speech")]  # noqa: E731

    def says(text):
        """Type text and return the reply's text."""
        sim.received.clear()
        sim.type_text(text)
        # Both: an approved turn sends its reply before turn.end, an unapproved one (the approve command) after.
        assert sim.wait_for(lambda: sim.last_received("turn.end") is not None
                            and sim.last_received("reply") is not None, timeout=90), sim.received
        return sim.last_received("reply").get("text", "")

    assert sim.wait_for(lambda: sim.status().get("pairing_code"), timeout=60)
    approved = _hermes(gateway["home"], "pairing", "approve", "gadget", sim.status()["pairing_code"])
    assert approved.returncode == 0, approved.stdout + approved.stderr
    assert sim.wait_screen("ready", timeout=30)
    assert [p["id"] for p in sim.last_received("welcome")["profiles"]] == ["default", "ops"]
    assert sim.wait_for(lambda: faces() and faces()[-1]["hash"] == digest["default"], timeout=30)
    assert "You said: hello default" in says("hello default")
    assert chats()[-1]["model"] == "fake-gadget-model"

    # Switching from the device's settings brings the ops face before ops knows the device.
    _select_next_profile(sim)
    assert sim.wait_for(lambda: sim.last_received("profile") == {"type": "profile", "profile": "ops"}, timeout=30)
    assert sim.wait_for(lambda: faces() and faces()[-1]["hash"] == digest["ops"], timeout=30)

    # Ops pairs on its own: the device shows its approve command, then ops's model answers.
    asked = len(chats())
    offer = re.search(r"hermes -p ops pairing approve gadget (\w+)", says("hello ops"))
    assert offer, sim.received
    assert len(chats()) == asked  # an unknown device reaches no model
    approved = _hermes(gateway["home"], "-p", "ops", "pairing", "approve", "gadget", offer.group(1))
    assert approved.returncode == 0, approved.stdout + approved.stderr
    voiced = len(spoken())
    assert "You said: hello ops" in says("hello ops")
    assert chats()[-1]["model"] == "fake-ops-model"
    assert sim.wait_for(lambda: len(spoken()) > voiced, timeout=30)  # ops speaks through its own TTS settings

    # The device's dashboard lists the session that turn ran in ops.
    listed = _hermes(gateway["home"], "-p", "ops", "sessions", "list")
    ops_session = re.findall(r"\b\d{8}_\d{6}_\w+", listed.stdout)
    assert len(ops_session) == 1, listed.stdout + listed.stderr
    assert sim.wait_for(lambda: any(row["id"] == ops_session[0][-4:] for m in sim.received
                                    if m["type"] == "dashboard" for row in m["sessions"]), timeout=10)

    # And back: the default face and the default profile's model again.
    _select_next_profile(sim)
    assert sim.wait_for(lambda: sim.last_received("profile") == {"type": "profile", "profile": "default"},
                        timeout=30)
    assert sim.wait_for(lambda: faces() and faces()[-1]["hash"] == digest["default"], timeout=30)
    assert "You said: back again" in says("back again")
    assert chats()[-1]["model"] == "fake-gadget-model"


@pytest.mark.parametrize("two_profile_gateway", ["admin"], indirect=True)
def test_bot_chat_moves_a_profiles_bot_chat_onto_the_gadget_through_hermes(two_profile_gateway, make_sim, tmp_path):
    """hermes gadget bot-chat end to end: Hermes's own /resume handler moves ops's Bot Chat onto the
    gadget's chat, and the row in ops's state.db says so."""
    import base64
    import json
    import sqlite3

    gateway = two_profile_gateway
    home = gateway["home"]
    made = _hermes(home, "-p", "ops", "chat", "-c", "Bot Chat", "--create-if-missing", "-q", "hello ops")
    assert made.returncode == 0, made.stdout + made.stderr
    state = tmp_path / "admin-device"
    state.mkdir()
    (state / "nvs.json").write_text(json.dumps({"device_key": base64.b64encode(ADMIN_KEY).decode()}), encoding="utf-8")
    sim = make_sim(gateway["url"], name="Lead", state="admin-device")
    assert sim.wait_for(lambda: sim.status().get("pairing_code"), timeout=60)
    assert sim.status()["device_id"] == ADMIN_DEVICE
    approved = _hermes(home, "pairing", "approve", "gadget", sim.status()["pairing_code"])
    assert approved.returncode == 0, approved.stdout + approved.stderr
    assert sim.wait_screen("ready", timeout=30)

    def bot_chat_row():
        conn = sqlite3.connect(home / "profiles" / "ops" / "state.db")
        try:
            return conn.execute("SELECT source, chat_id FROM sessions WHERE title = 'Bot Chat'").fetchone()
        finally:
            conn.close()

    assert bot_chat_row()[0] != "gadget"
    _select_next_profile(sim)  # ops
    assert sim.wait_for(lambda: sim.last_received("profile") == {"type": "profile", "profile": "ops"}, timeout=30)

    def says(text):
        sim.received.clear()
        sim.type_text(text)
        assert sim.wait_for(lambda: sim.last_received("turn.end") is not None
                            and sim.last_received("reply") is not None, timeout=90), sim.received
        return sim.last_received("reply").get("text", "")

    offer = re.search(r"hermes -p ops pairing approve gadget (\w+)", says("hello ops"))
    assert offer, sim.received
    approved = _hermes(home, "-p", "ops", "pairing", "approve", "gadget", offer.group(1))
    assert approved.returncode == 0, approved.stdout + approved.stderr
    moved = _hermes(home, "gadget", "bot-chat", "Lead", "ops", "--timeout", "90")
    assert moved.returncode == 0, moved.stdout + moved.stderr
    assert "now talks in ops's Bot Chat" in moved.stdout
    assert bot_chat_row() == ("gadget", ADMIN_DEVICE)
    assert sim.status().get("profile") == "ops"


@pytest.fixture
def live_service(loop_thread):
    from fakes.fake_live import FakeLive

    async def script(s):
        await s.heard()
        await s.transcript("hello there")
        await s.ask("d1")
        result = await s.result()
        assert "Something went wrong" not in result["content"], result
        await s.say("That was the answer.")

    server = FakeLive(script)
    live_service.server = server
    yield loop_thread.run(server.start())
    loop_thread.run(server.stop())
    assert server.failed == []


@pytest.mark.parametrize("gateway", ["live_service"], indirect=True)
def test_the_live_voice_asks_the_agent(gateway, make_sim):
    from fakes.fake_live import tone

    sim = make_sim(gateway["url"], name="Live Gadget")
    assert sim.wait_for(lambda: sim.status().get("pairing_code"), timeout=60)
    approved = _hermes(gateway["home"], "pairing", "approve", "gadget", sim.status()["pairing_code"])
    assert approved.returncode == 0, approved.stdout + approved.stderr
    assert sim.wait_screen("ready", timeout=30)
    sim.speak_pcm(tone(700))
    assert sim.wait_for(lambda: any(m.get("type") == "turn.end" and m.get("turn") for m in sim.received), timeout=60)
    assert live_service.server.sessions, (gateway["home"] / "logs" / "gateway.log").read_text(errors="replace")[-3000:]
    session = live_service.server.sessions[0]
    answer, = [m["content"] for m in session.messages if m["type"] == "session.commentary.append"]
    assert answer.strip()
    assert sim.last_received("turn.end")["outcome"] == "success"
    assert sim.last_received("audio.start") is not None
    assert answer.split()[0] in sim.last_received("reply")["text"]
