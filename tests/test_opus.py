"""Opus speaker audio: negotiated from the device's formats, encoded per frame, paced by audio time."""

from __future__ import annotations

import asyncio
import ctypes
import json
import math
import os
import struct
from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from hermes_gadget_plugin import hub as hubmod
from hermes_gadget_plugin import opus, protocol
from hermes_gadget_plugin.hub import HubDelegate

RATE = 16000
FRAME_BYTES = RATE * 2 * hubmod.AUDIO_FRAME_MS // 1000

# CI sets HG_REQUIRE_LIBOPUS=1 after installing libopus, so a missing library fails there instead of skipping.
needs_libopus = pytest.mark.skipif(
    not opus.available() and not os.environ.get("HG_REQUIRE_LIBOPUS"), reason="libopus is not installed")


@pytest.mark.skipif(not os.environ.get("HG_REQUIRE_LIBOPUS"), reason="libopus not required here")
def test_libopus_present_when_required():
    assert opus.available(), "HG_REQUIRE_LIBOPUS is set but libopus did not load"


@pytest.mark.parametrize("prefix", ["/opt/homebrew", "/usr/local"])
def test_standalone_mac_finds_homebrew_opus(monkeypatch, prefix):
    library = Mock()
    path = prefix + "/lib/libopus.dylib"
    tried = []

    def load(name):
        tried.append(name)
        if name != path:
            raise OSError(name)
        return library

    monkeypatch.setattr(opus, "_tried", False)
    monkeypatch.setattr(opus, "_lib", None)
    monkeypatch.setattr(opus.sys, "platform", "darwin")
    monkeypatch.setattr(ctypes.util, "find_library", lambda name: None)
    monkeypatch.setattr(ctypes, "CDLL", load)
    assert opus._load() is library
    assert tried.index("libopus.dylib") < tried.index(path)


class Session:
    speaker_rate = RATE

    def __init__(self, formats, bitrate=24000):
        self.caps = {"speaker": {"rate": RATE, "format": "pcm16", "formats": formats}} if formats else {
            "speaker": {"rate": RATE, "format": "pcm16"}}
        self.hub = SimpleNamespace(opus_bitrate=bitrate)
        self.device_id = "hg-test"
        self.messages: list[dict] = []
        self.frames: list[bytes] = []

    speaker_formats = hubmod.DeviceSession.speaker_formats

    async def send_json(self, message: dict):
        self.messages.append(message)

    async def send_binary(self, data: bytes):
        self.frames.append(data)


def _tone(frames: int) -> bytes:
    n = frames * FRAME_BYTES // 2
    return b"".join(struct.pack("<h", int(9000 * math.sin(2 * math.pi * 300 * i / RATE))) for i in range(n))


async def _play(session, pcm: bytes):
    out = hubmod.AudioOut(session, stream=3, src_rate=RATE)
    await out.start()
    out.write(pcm)
    out.finish()
    await asyncio.wait_for(out.done.wait(), 10)
    return out


def test_speaker_formats_always_include_pcm16():
    assert Session(None).speaker_formats == ["pcm16"]
    assert Session(["pcm16", "opus"]).speaker_formats == ["pcm16", "opus"]
    assert Session(["opus"]).speaker_formats == ["pcm16", "opus"]
    assert Session("opus").speaker_formats == ["pcm16"]  # malformed: ignored


@pytest.mark.parametrize("formats, bitrate", [(None, 24000), (["pcm16"], 24000), (["pcm16", "opus"], 0)])
def test_pcm16_unless_the_device_decodes_opus_and_it_is_enabled(formats, bitrate):
    session = Session(formats, bitrate)
    out = asyncio.run(_play(session, _tone(3)))
    assert out.format == "pcm16"
    assert session.messages[0]["format"] == "pcm16"
    assert all(len(f) == protocol.BINARY_HEADER + FRAME_BYTES for f in session.frames)


@needs_libopus
def test_opus_frames_are_small_paced_by_audio_time_and_decode_back():
    session = Session(["pcm16", "opus"])
    pcm = _tone(25) + _tone(1)[: FRAME_BYTES // 2]  # one second plus a partial frame
    out = asyncio.run(_play(session, pcm))
    assert out.format == "opus" and session.messages[0]["format"] == "opus"
    assert session.messages[-1]["type"] == "audio.end"
    assert len(session.frames) == 26  # one packet per frame, the partial one padded
    payloads = [f[protocol.BINARY_HEADER:] for f in session.frames]
    assert sum(map(len, payloads)) < len(pcm) / 6  # 24 kbps against 256 kbps of PCM16
    # Pacing counts the audio sent, not the bytes on the wire.
    assert out.sent_seconds == pytest.approx(len(pcm) / 2 / RATE)

    # Decode with libopus, as the device does, and compare with the source tone.
    decoder = opus.Decoder(RATE)
    decoded: list[int] = []
    for p in payloads:
        out_pcm = decoder.decode(p)
        assert len(out_pcm) == FRAME_BYTES
        decoded.extend(struct.unpack(f"<{FRAME_BYTES // 2}h", out_pcm))
    src = struct.unpack(f"<{len(pcm) // 2}h", pcm)
    # Skip the codec's start-up delay, then the tone must come through closely.
    lag = max(range(0, 400), key=lambda d: sum(src[i] * decoded[i + d] for i in range(2000, 6000)))
    a, b = src[2000:12000], decoded[2000 + lag:12000 + lag]
    corr = sum(x * y for x, y in zip(a, b)) / math.sqrt(sum(x * x for x in a) * sum(y * y for y in b))
    assert corr > 0.9


# --- recordings ---------------------------------------------------------------------------------

def _sine(seconds: float, rate: int = RATE) -> bytes:
    return b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * 440 * i / rate)))
                    for i in range(int(rate * seconds)))


class MicSession:
    device_id = "hg-test"
    caps: dict = {}

    def __init__(self):
        self._upload = None
        self.spawned: list = []
        self.notices: list[str] = []
        self.ends: list[str] = []

    def spawn(self, coro):
        self.spawned.append(asyncio.ensure_future(coro))

    async def send_notice(self, text):
        self.notices.append(text)

    async def turn_end(self, turn, outcome="success"):
        self.ends.append(outcome)

    def end_playback(self, outcome):
        pass

    async def stop_audio(self):
        pass


def _record(packets, *, rate=RATE, **hub_args):
    heard = []

    class Delegate(HubDelegate):
        async def on_utterance(self, session, msg_id, wav, seconds):
            heard.append((wav, seconds))

    session, hub = MicSession(), hubmod.DeviceHub(None, Delegate(), **hub_args)

    async def run():
        await hub._h_audio_start(session, protocol.message("audio.start", id="a1", stream=3, rate=rate, format="opus"))
        for seq, packet in enumerate(packets):
            hub._on_binary(session, protocol.binary(protocol.CHANNEL_AUDIO, 3, seq, packet))
        await hub._h_audio_end(session, protocol.message("audio.end", id="a1", stream=3))
        await asyncio.gather(*session.spawned)

    asyncio.run(run())
    return session, heard


@needs_libopus
@pytest.mark.parametrize("rate", [16000, 24000])
def test_an_opus_recording_reaches_hermes_as_pcm(rate):
    pcm, size = _sine(1.0, rate), rate * 2 * hubmod.AUDIO_FRAME_MS // 1000
    encoder = opus.Encoder(rate, 24000)
    packets = [encoder.encode(pcm[i:i + size]) for i in range(0, len(pcm), size)]
    assert sum(map(len, packets)) < len(pcm) / 5
    session, heard = _record(packets, rate=rate)
    assert not session.notices
    wav, seconds = heard[0]
    assert abs(seconds - 1.0) < 0.001
    samples = struct.unpack(f"<{(len(wav) - 44) // 2}h", wav[44:])
    crossings = sum(1 for a, b in zip(samples, samples[1:]) if a < 0 <= b)
    assert abs(crossings - 440) < 15  # the same tone, not noise
    assert max(samples) > 5000


@needs_libopus
def test_a_frame_that_is_not_opus_is_left_out(caplog):
    encoder = opus.Encoder(RATE, 24000)
    good = [encoder.encode(_sine(0.04)) for _ in range(10)]
    # Code 3 with a frame count of zero is invalid, whatever follows.
    session, heard = _record([*good, b"\x03\x00", b"", b"x" * 4000])
    assert abs(heard[0][1] - 0.4) < 0.001
    assert "3 frames of recording a1 were not Opus" in caplog.text


@needs_libopus
def test_an_opus_recording_keeps_to_the_time_limit():
    encoder = opus.Encoder(RATE, 24000)
    _, heard = _record([encoder.encode(_sine(0.04)) for _ in range(50)], max_utterance_s=1)
    assert heard[0][1] == 1.0


def test_an_opus_recording_without_libopus_is_refused(monkeypatch):
    monkeypatch.setattr(opus, "available", lambda: False)
    session, heard = _record([b"\xf8\xff\xfe"] * 20)
    assert session.notices[0] == "Unsupported audio format 'opus'"
    assert not heard and session.ends == ["cancelled"]


async def _welcome(monkeypatch, tmp_path, mic, on, library) -> dict:
    from test_plugin_units import _DeviceSocket

    from hermes_gadget_plugin.store import DeviceStore

    monkeypatch.setattr(opus, "available", lambda: library)
    key = bytes(range(32))
    hub = hubmod.DeviceHub(DeviceStore(tmp_path), hubmod.HubDelegate(), mic_opus=on)
    ws = _DeviceSocket(key)
    hello = json.loads(ws.inbox.get_nowait())
    ws.inbox.put_nowait(json.dumps({**hello, "caps": {"mic": mic}}))
    hub.store.enroll(ws.device_id, key)
    hub.store.confirm(ws.device_id)
    task = asyncio.create_task(hub._handle(ws))
    for _ in range(200):
        if any(m["type"] == "welcome" for m in ws.sent):
            break
        await asyncio.sleep(0.01)
    ws.inbox.put_nowait(None)
    await hub.stop()
    await asyncio.gather(task, return_exceptions=True)
    return next(m for m in ws.sent if m["type"] == "welcome")


@pytest.mark.parametrize("mic, on, library, expected", [
    ({"formats": ["pcm16", "opus"]}, True, True, True),
    ({"formats": ["pcm16", "opus"]}, False, True, False),
    ({"formats": ["pcm16", "opus"]}, True, False, False),
    ({"format": "pcm16"}, True, True, False),
    ({"formats": "opus"}, True, True, False),
    ("opus", True, True, False),
])
def test_the_welcome_asks_for_opus_only_when_both_ends_can(monkeypatch, tmp_path, mic, on, library, expected):
    welcome = asyncio.run(_welcome(monkeypatch, tmp_path, mic, on, library))
    assert welcome.get("mic") == ({"format": "opus"} if expected else None)
