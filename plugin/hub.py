"""Device hub: the WebSocket endpoint gadgets connect to.

Owns transport, authentication, enrollment, heartbeats, audio upload assembly,
paced audio playback, images and device actions. It knows nothing about
Hermes: a ``HubDelegate`` decides what a device message means. The Hermes
platform adapter is one delegate; the standalone development server
(``hermes-gadget devserver``) is another, so both run this exact code.
"""

from __future__ import annotations

import asyncio
import base64
import json
import logging
import math
import secrets
import time
import uuid
from dataclasses import dataclass, field
from typing import Any, Optional

from . import audio, opus, protocol, timing
from .face import ColourFace, ProfileFace
from .store import DeviceStore

log = logging.getLogger("hermes_gadget.hub")

HANDSHAKE_TIMEOUT_S = 10.0
NAME_LOOKUP_S = 0.2          # optional greeting, including live approvals
FACE_LOOKUP_S = 1.5          # how long a welcome waits to learn the face's hash (devices give up after 10 s)
AUDIO_FRAME_MS = 40          # outbound audio frame duration
PLAYBACK_LEAD_S = 0.5        # how far ahead of real time playback audio is sent, at least
PLAYBACK_LEAD_MAX_S = 3.0    # the most a device's announced buffer can raise the lead to
IMAGE_CHUNK_BYTES = 4096
MAX_THUMB_PX = 128           # the largest profile thumbnail a device may ask for (caps.faces.thumbs)
MAX_THUMBS = 32              # the profiles a device keeps from welcome, and so thumbnails at most
MIN_UTTERANCE_S = 0.25
MAX_FRAME_BYTES = 1 << 20
MAX_CARD_ITEMS = 12          # list rows a structured card carries, at most (caps.card.items may be fewer)
MAX_CHOICE_OPTIONS = 6       # answers a choice carries, at most (caps.choice.options may be fewer)
PROGRESS_BAR_CELLS = 10      # the text bar a plain card shows in place of a progress bar
MAX_PENDING_DEVICES = 16     # unapproved devices the store keeps, in total...
MAX_PENDING_PER_ADDRESS = 4  # ...and from one network address


def short_utterance_notice(session: "DeviceSession") -> str:
    """The retry hint, worded for how this device takes speech."""
    if "touch" in (session.caps.get("inputs") or []):
        return ("Didn't catch that - tap and speak" if session.caps.get("talk_mode") == "tap"
                else "Didn't catch that - hold the screen while speaking")
    return "Didn't catch that - hold the button while speaking"


_LOOK_UP = object()  # update_face(): find the face first
_UNSURE = object()  # face_hash while a face is on its way: the old one, the new one or none


class HubDelegate:
    """Decides what device traffic means. Every method has a no-op default."""

    async def is_paired(self, session: "DeviceSession") -> bool:
        return True

    def profiles(self, session: "DeviceSession | None" = None) -> list[dict]:
        """Hermes profiles ``session`` may switch between, as ``[{"id", "name"}]``; empty disables switching."""
        return []

    async def select_profile(self, session: "DeviceSession", profile: str) -> str | None:
        """Bind ``session`` to ``profile`` (set ``session.profile``); return None, or why not."""
        return "unknown"

    async def agent_name(self, session: "DeviceSession") -> str | None:
        """The name a paired device greets with in place of "Hermes" (``welcome.name``); None keeps "Hermes"."""
        return None

    async def face(self, session: "DeviceSession") -> ProfileFace | None:
        """The face of the profile answering ``session`` (docs/protocol.md#faces), or None for the mascot.
        Return quickly: the welcome waits for its hash. Slow work belongs in ``ProfileFace.load``."""
        return None

    async def thumb(self, session: "DeviceSession", profile: str) -> ProfileFace | None:
        """``profile``'s thumbnail for ``session``'s profile grid (docs/protocol.md#profile-thumbnails):
        its ``load`` gives ``session.thumb_px`` square RGB565. None: the device shows the initial."""
        return None

    def language(self, session: "DeviceSession") -> Optional[str]:
        """The language id ``welcome`` names for a device left on ``auto`` (e.g. ``"es"``), or None."""
        return None

    async def on_ready(self, session: "DeviceSession") -> None:
        pass

    async def on_text(self, session: "DeviceSession", msg_id: str, text: str) -> None:
        pass

    async def on_utterance(self, session: "DeviceSession", msg_id: str, wav: bytes, seconds: float) -> None:
        pass

    # A recording as it arrives, for a delegate that listens along (live voice). Called on the receive
    # loop, so these return at once. on_utterance follows a recording that was not dropped.

    def on_recording_start(self, session: "DeviceSession", rate: int, direct: bool) -> None:
        """``direct`` is False for one made in interpreter mode, or sent whole after a lost connection."""

    def on_recording_audio(self, session: "DeviceSession", pcm: bytes) -> None:
        pass

    def on_recording_drop(self, session: "DeviceSession") -> None:
        """It was cancelled, or was too short."""

    async def on_cancel(self, session: "DeviceSession") -> None:
        pass

    def interprets(self, session: "DeviceSession") -> bool:
        """Whether ``session``'s device is in interpreter mode. Whoever holds it then may not be its
        owner, so the hub shows it no choice and takes no answer from it. The delegate that runs the
        mode is the one that knows."""
        return False

    async def on_interpret_flip(self, session: "DeviceSession") -> None:
        """The device's user switched which language is spoken next (interpreter mode)."""

    # What a device types or records while it believes it interprets arrives here, never in on_text
    # or on_utterance: it may be a stranger's words, so it is translated or dropped, not answered.
    # A delegate that does not interpret tells the device that the mode is off.

    async def on_interpret_text(self, session: "DeviceSession", msg_id: str, text: str) -> None:
        await session.refuse_interpreted()

    async def on_interpret_utterance(self, session: "DeviceSession", msg_id: str, wav: bytes, seconds: float) -> None:
        await session.refuse_interpreted()

    async def on_interpret_stop(self, session: "DeviceSession") -> None:
        """The device's user asked to leave interpreter mode (CANCEL held)."""
        await session.refuse_interpreted("Interpreter off")

    async def on_new_session(self, session: "DeviceSession") -> None:
        pass

    async def on_prompt_reply(self, session: "DeviceSession", prompt_id: str, yes: bool) -> None:
        pass

    async def on_event(self, session: "DeviceSession", name: str, data: Any, notify: bool) -> None:
        pass

    async def on_state(self, session: "DeviceSession", sensors: dict) -> None:
        pass

    async def on_disconnect(self, session: "DeviceSession") -> None:
        pass


class Rejected(Exception):
    def __init__(self, code: str, message: str):
        super().__init__(message)
        self.code = code
        self.message = message


def plain_card_body(body: str, items: list[str] | None = None, progress: int | None = None,
                    qr: str | None = None) -> str:
    """A structured card as the body of a plain one, for a device without ``caps.card`` (or a
    code it cannot draw): a text bar, the body, one line per item and the code's text."""
    parts = []
    if progress is not None:
        filled = progress * PROGRESS_BAR_CELLS // 100
        parts.append(f"[{'#' * filled}{'-' * (PROGRESS_BAR_CELLS - filled)}] {progress}%")
    if body:
        parts.append(body)
    parts.extend(f"* {item}" for item in items or [])
    if qr:
        parts.append(qr)
    return "\n".join(parts)


class ActionError(RuntimeError):
    pass


def _formats(cap: Any) -> list[str]:
    formats = cap.get("formats") if isinstance(cap, dict) else None
    names = [f for f in formats if isinstance(f, str)] if isinstance(formats, list) else []
    return names if "pcm16" in names else ["pcm16", *names]


@dataclass
class _Upload:
    id: str
    stream: int
    rate: int
    started: float
    pcm: bytearray = field(default_factory=bytearray)
    next_seq: int = 0
    gaps: int = 0
    truncated: bool = False
    interpret: bool = False  # recorded in interpreter mode: never an utterance to answer
    decoder: opus.Decoder | None = None  # the frames are Opus packets
    undecoded: int = 0
    resent: bool = False  # recorded through a lost connection: it arrives faster than it was spoken


@dataclass
class _Held:
    """Screen updates held back while a device's screen is dark (docs/protocol.md#screen-sleep).

    Only the latest of each is kept: one status phrase, one dashboard, and one card
    or image (the newer replaces the older, as it would on screen).
    """
    status: str | None = None
    dashboard: dict | None = None
    view: tuple | None = None  # ("card", title, body, extras) or ("image", width, height, rgb565)
    ttl_s: float = 0
    held_at: float = 0.0


class AudioOut:
    """One outbound audio stream, resampled to the device rate and paced.

    Frames are sent at most the session's ``playback_lead_s`` ahead of real time:
    half the buffer the device announces (``caps.speaker.buffer_ms``), between
    ``PLAYBACK_LEAD_S`` and ``PLAYBACK_LEAD_MAX_S``, so a burst never overflows it.
    ``finish()`` returns immediately; the pump sends the tail and ``audio.end`` in
    the background.
    """

    def __init__(self, session: "DeviceSession", stream: int, src_rate: int, channels: int = 1):
        self._session = session
        self.stream = stream
        self.rate = session.speaker_rate
        self._lead = getattr(session, "playback_lead_s", PLAYBACK_LEAD_S)
        self._resampler = audio.Resampler(src_rate, self.rate, channels)
        self._frame_bytes = max(2, self.rate * 2 * AUDIO_FRAME_MS // 1000)
        # Opus when the device decodes it and the host has libopus: one packet per frame.
        self._turn: str | None = None  # the turn it speaks for; None for a gadget_play sound
        self._encoder: opus.Encoder | None = None
        bitrate = session.hub.opus_bitrate
        if bitrate > 0 and "opus" in session.speaker_formats and opus.available():
            try:
                self._encoder = opus.Encoder(self.rate, bitrate)
            except (RuntimeError, ValueError) as exc:
                log.info("PCM16 for %s: %s", session.device_id, exc)
        self.format = "opus" if self._encoder else "pcm16"
        self._buf = bytearray()
        self._queue: asyncio.Queue[bytes | None] = asyncio.Queue()
        self._task: asyncio.Task | None = None
        self.closed = False
        self.aborted = False
        self.failed = False  # the connection dropped before the stream was all sent
        self.sent_seconds = 0.0
        self.done = asyncio.Event()  # everything was sent (or the stream was aborted or failed)
        self._played_at = 0.0  # loop time at which the device has played what was sent

    async def start(self, *, turn: str | None = None) -> None:
        self._turn = turn
        _note(self._session, state="speaking")
        await self._session.send_json(
            protocol.message("audio.start", stream=self.stream, rate=self.rate, format=self.format, turn=turn))
        self._task = asyncio.create_task(self._pump())

    def write(self, pcm: bytes) -> None:
        if self.closed:
            return
        self._buf += self._resampler.process(pcm)
        fb = self._frame_bytes
        while len(self._buf) >= fb:
            self._queue.put_nowait(bytes(self._buf[:fb]))
            del self._buf[:fb]

    def finish(self) -> None:
        if self.closed:
            return
        self.closed = True
        if self._buf:
            self._queue.put_nowait(bytes(self._buf))
            self._buf.clear()
        self._queue.put_nowait(None)

    async def abort(self) -> None:
        if self.aborted:
            return
        self.closed = self.aborted = True
        _note(self._session, state="ready")
        if self._task:
            self._task.cancel()
        try:
            await self._session.send_json(protocol.message("audio.abort", stream=self.stream))
        except Exception:
            pass
        finally:
            self.done.set()

    @property
    def backlog_s(self) -> float:
        """Audio written but not yet sent. A long source is written no faster than this drains."""
        return self._queue.qsize() * AUDIO_FRAME_MS / 1000

    @property
    def playing(self) -> bool:
        """Still being sent, or sent and still in the device's buffer. A new stream now would cut it off."""
        if not self.done.is_set():
            return True
        return not (self.aborted or self.failed) and asyncio.get_running_loop().time() < self._played_at

    async def wait_played(self) -> None:
        """Wait until the device has played the whole stream, not just received it: frames go out up to
        the playback lead ahead of real time, and a device drops what it has buffered when the next
        stream starts."""
        await self.done.wait()
        if not (self.aborted or self.failed):
            remaining = self._played_at - asyncio.get_running_loop().time()
            if remaining > 0:
                await asyncio.sleep(remaining)

    async def _pump(self) -> None:
        loop = asyncio.get_running_loop()
        seq = 0
        base = None
        try:
            while True:
                frame = await self._queue.get()
                if frame is None:
                    break
                if base is None:
                    # Clock starts at the first audio frame, not at pump start:
                    # TTS time-to-first-audio is not a stall and must not rebase.
                    base = loop.time()
                ahead = self.sent_seconds - (loop.time() - base)
                if ahead < 0:
                    # The producer stalled: playback is caught up, so restart the clock here.
                    # (Moving `base` by `ahead` went the wrong way and let the rest of the
                    # reply out in one burst after the first stall.)
                    base = loop.time() - self.sent_seconds
                elif ahead > self._lead:
                    await asyncio.sleep(ahead - self._lead)
                payload = frame
                if self._encoder:
                    # Opus takes whole frames: pad the last one with silence.
                    payload = self._encoder.encode(frame.ljust(self._frame_bytes, b"\0"))
                await self._session.send_binary(protocol.binary(protocol.CHANNEL_AUDIO, self.stream, seq, payload))
                if seq == 0 and self._turn:
                    _timer(self._session).mark("first_audio", self._turn)
                seq += 1
                self.sent_seconds += len(frame) / 2 / self.rate  # paced by audio time, not bytes
            await self._session.send_json(protocol.message("audio.end", stream=self.stream))
        except asyncio.CancelledError:
            pass
        except Exception as exc:  # connection dropped mid-stream
            self.failed = True
            log.debug("audio pump stopped: %s", exc)
        finally:
            self._played_at = (base if base is not None else loop.time()) + self.sent_seconds
            if self._encoder:
                self._encoder.close()
            # The device plays what it buffered after the last frame goes out; the mirror says so.
            activity = getattr(self._session, "activity", None) or {}
            if getattr(self._session, "_audio_out", None) in (self, None) and activity.get("state") == "speaking":
                _note(self._session, state="ready", ready_after=time.time() + min(self._lead, 3.0))
            self.done.set()


def _note(session, **changes) -> None:
    """Record what a device shows, for the Desktop mirror; a stand-in session without it is fine."""
    note = getattr(session, "note", None)
    if callable(note):
        note(**changes)


def _timer(session) -> timing.TurnTimer:
    """The session's turn timer; a stand-in session without one gets one nobody reads."""
    return getattr(session, "timer", None) or timing.TurnTimer()


class DeviceSession:
    """One authenticated device connection."""

    def __init__(self, hub: "DeviceHub", ws, hello: dict):
        self.hub = hub
        self._ws = ws
        self.session_id = uuid.uuid4().hex[:12]
        self.device_id: str = hello["device_id"]
        self.name: str = str(hello.get("name") or self.device_id)[:64]
        self.board: str = str(hello.get("board") or "unknown")[:64]
        self.firmware: str = str(hello.get("firmware") or "")[:32]
        caps = hello.get("caps")
        self.caps: dict = caps if isinstance(caps, dict) else {}
        self.actions: list[dict] = [
            a for a in (hello.get("actions") or [])
            if isinstance(a, dict) and isinstance(a.get("name"), str) and a["name"]
        ]
        sensors = hello.get("sensors")
        self.sensors: dict = dict(sensors) if isinstance(sensors, dict) else {}
        self.sensors_at: float = time.time() if self.sensors else 0.0
        # The device reports this in hello and in state when it changes; firmware that
        # doesn't counts as always lit, so nothing is held back for it.
        self.display_sleeping: bool = hello.get("display_sleeping") is True
        self.paired = False
        self._pairing_revision = 0
        self.unpaired_reason: str | None = None  # why no pairing code can let it in, as last sent
        self.profile = "default"  # the Hermes profile that answers this device
        self.face_hash: str | None | object = None  # the face the device holds; None is the mascot
        # The profile the device takes as its own, which a face must name: the last `profile` or
        # `welcome.profile`, else the one it named in hello. A gadget route doesn't change it.
        self.device_profile = "default"
        self.connected_at = time.time()
        self.last_rx = time.monotonic()
        # What the device's screen is showing, for the Desktop page's live mirror (status.json):
        # ready, listening, thinking or speaking, with what Hermes heard and the reply so far.
        self.activity: dict = {"state": "ready", "heard": "", "reply": "", "status": "", "at": time.time()}
        # In interpreter mode what is heard and replied may be a stranger's words: the mirror gets none.
        self.private = False
        self.timer = timing.TurnTimer()  # how long each stage of a turn takes (plugin/timing.py)
        self.closed = False
        self._send_lock = asyncio.Lock()
        self._upload: _Upload | None = None
        self._audio_out: AudioOut | None = None
        self.playback = None  # a gadget_play playback, waiting or playing (playback.Playback)
        self.playback_lock = asyncio.Lock()  # one gadget_play start or stop at a time
        self._stream_counter = 0
        self._pending: dict[str, asyncio.Future] = {}
        self._tasks: set[asyncio.Task] = set()
        self._face_task: asyncio.Task | None = None  # update_face(): at most one, ended with the session
        # The profiles last offered (by the welcome or a `profiles` message), and the thumbnails the device
        # holds for them (profile -> hash): what it named in hello, until the welcome says which it keeps.
        self.roster: list[dict] = []
        self.roster_ids: list[str] = []
        self.welcomed = False   # the welcome is out: a `profiles` push before it would be ignored
        self._roster_gen = 0    # bumped by each `profiles` push: a thumbnail started before it is stale
        held = hello.get("thumbs")
        self.thumb_hashes: dict[str, str] = {
            str(k): v for k, v in held.items() if isinstance(v, str) and 0 < len(v) <= 64
        } if isinstance(held, dict) and self.thumb_px else {}
        self._thumb_task: asyncio.Task | None = None  # update_thumbs(): one at a time
        # profile -> the hash of a thumbnail that could not be made: not tried again until the hash changes
        self._thumb_failed: dict[str, str] = {}
        self._thumbs_offered: set[str] | None = None  # the served profiles at the last pairing check
        self._thumbs_dirty = False
        self._ota_inbox: asyncio.Queue | None = None  # the device's ota.* replies, while an update runs
        self._dashboard_sent: dict | None = None  # the last dashboard this connection delivered
        self._dashboards = 0  # dashboards offered, sent or held
        # The choice on the device's screen: its id, how many answers it has, and the future a
        # choice.reply resolves. Kept apart from _pending, whose ids action.result and diag answer.
        self._choice: tuple[str, int, asyncio.Future] | None = None

    # -- capabilities -----------------------------------------------------------

    @property
    def display(self) -> dict:
        d = self.caps.get("display")
        return d if isinstance(d, dict) else {}

    @property
    def has_speaker(self) -> bool:
        return isinstance(self.caps.get("speaker"), dict)

    @property
    def audio_playing(self) -> bool:
        """Speech is still being sent or played; a new stream would cut it off. Audio the agent
        plays with gadget_play does not count: speech waits for speech, and takes over from that."""
        out = self._audio_out
        if out is None or not out.playing:
            return False
        return self.playback is None or self.playback.out is not out

    @property
    def speaker_formats(self) -> list[str]:
        """Speaker audio formats the device decodes; PCM16 always."""
        return _formats(self.caps.get("speaker"))

    @property
    def mic_formats(self) -> list[str]:
        """Microphone audio formats the device can send; PCM16 always."""
        return _formats(self.caps.get("mic"))

    @property
    def speaker_rate(self) -> int:
        spk = self.caps.get("speaker") or {}
        return int(spk.get("rate") or 16000) if isinstance(spk, dict) else 16000

    @property
    def playback_lead_s(self) -> float:
        """How far ahead of real time reply audio may go: half the playback buffer the device
        announces (``caps.speaker.buffer_ms``), within PLAYBACK_LEAD_S..PLAYBACK_LEAD_MAX_S.
        A device that doesn't announce one, or announces nonsense, gets PLAYBACK_LEAD_S."""
        spk = self.caps.get("speaker")
        buffer_ms = spk.get("buffer_ms") if isinstance(spk, dict) else None
        if type(buffer_ms) is not int or buffer_ms <= 0:
            return PLAYBACK_LEAD_S
        # Clamp the integer before dividing: a value past float range would raise OverflowError.
        buffer_ms = min(max(buffer_ms, int(PLAYBACK_LEAD_S * 2000)), int(PLAYBACK_LEAD_MAX_S * 2000))
        return buffer_ms / 2000

    @property
    def face_px(self) -> int:
        """The size the device draws a colour face at (docs/protocol.md#faces); 0: one-colour faces only."""
        faces = self.caps.get("faces")
        if isinstance(faces, dict) and type(faces.get("v")) is int and faces["v"] >= 2:
            px = faces.get("px")
            if type(px) is int and 1 <= px <= 256:
                return px
        return 0

    @property
    def face_frames(self) -> bool:
        """Whether the device's colour faces blink and talk (docs/protocol.md#faces)."""
        return self.face_px > 0 and self.caps["faces"].get("frames") is True

    @property
    def thumb_px(self) -> int:
        """The side of the profile thumbnails the device's grid takes (caps.faces.thumbs); 0: none."""
        px = self.face_px and self.caps["faces"].get("thumbs")
        return px if type(px) is int and 16 <= px <= MAX_THUMB_PX else 0

    def shows_faces(self) -> bool:
        """Whether the device draws the faces the server sends: one-colour ones, or colour ones too."""
        return self.caps.get("faces") == 1 or self.face_px > 0

    @property
    def charset(self) -> str:
        return str(self.display.get("charset") or "ascii")

    @property
    def image_box(self) -> tuple[int, int] | None:
        img = self.display.get("image")
        if not isinstance(img, dict) or img.get("format") != "rgb565":
            return None
        w, h = int(img.get("width") or 0), int(img.get("height") or 0)
        return (w, h) if w > 0 and h > 0 else None

    @property
    def dashboard_version(self) -> int:
        """The dashboard layout the device draws (``caps.dashboard.v``), or 0 when it has none."""
        dash = self.caps.get("dashboard")
        v = dash.get("v") if isinstance(dash, dict) else None
        return v if isinstance(v, int) and not isinstance(v, bool) and v > 0 else 0

    @staticmethod
    def _cap(value: Any, key: str) -> int:
        n = value.get(key) if isinstance(value, dict) else None
        return n if isinstance(n, int) and not isinstance(n, bool) and n > 0 else 0

    @property
    def card_items(self) -> int:
        """List rows a structured card may carry (``caps.card``), or 0 when the device draws plain cards only."""
        card = self.caps.get("card")
        return min(MAX_CARD_ITEMS, self._cap(card, "items")) if self._cap(card, "v") else 0

    @property
    def card_qr_bytes(self) -> int:
        """The longest code text the device draws on a card (``caps.card.qr``), in bytes; 0 for none."""
        card = self.caps.get("card")
        return self._cap(card, "qr") if self._cap(card, "v") else 0

    @property
    def choice_options(self) -> int:
        """Answers a choice may offer (``caps.choice``), or 0 when the device cannot take one."""
        choice = self.caps.get("choice")
        return min(MAX_CHOICE_OPTIONS, self._cap(choice, "options")) if self._cap(choice, "v") else 0

    @property
    def choice_title_box(self) -> tuple[int, int] | None:
        """The room a choice's question has above its answers: (columns, lines), from
        ``caps.choice.title_cols`` and ``title_lines``; None when the device does not say."""
        choice = self.caps.get("choice")
        cols, lines = self._cap(choice, "title_cols"), self._cap(choice, "title_lines")
        return (cols, lines) if cols and lines else None

    def action_names(self) -> list[str]:
        return [a["name"] for a in self.actions]

    # -- what the screen shows, for the Desktop mirror ------------------------------

    def note(self, **changes) -> None:
        """Record a change to what the device shows. Text is cut short: this is a mirror, not a log."""
        for key, value in changes.items():
            if self.private and key in ("heard", "reply"):
                value = ""
            self.activity[key] = value[:280] if isinstance(value, str) else value
        self.activity["at"] = time.time()

    # -- outbound -----------------------------------------------------------------

    async def send_json(self, obj: dict) -> None:
        payload = json.dumps({k: v for k, v in obj.items() if v is not None}, separators=(",", ":"))
        async with self._send_lock:
            await self._ws.send(payload)

    async def send_binary(self, data: bytes) -> None:
        async with self._send_lock:
            await self._ws.send(data)

    async def send_reply(self, text: str, *, turn: str | None = None, interim: bool = False) -> None:
        if not interim:
            self.note(reply=text)
            self.timer.mark("first_text", turn)
        await self.send_json(protocol.message("reply", text=text, turn=turn, interim=interim or None))

    async def send_delta(self, text: str, *, turn: str | None = None) -> None:
        self.note(reply=text)
        self.timer.mark("first_text", turn)
        await self.send_json(protocol.message("reply.delta", text=text, turn=turn))

    async def send_transcript(self, text: str) -> None:
        self.note(heard=text)
        self.timer.mark("transcript")
        await self.send_json(protocol.message("transcript", text=text))

    async def send_status(self, text: str) -> bool:
        """Show the working-state phrase. False when it is held until the screen lights up."""
        if self.display_sleeping:
            self.hub._hold(self.device_id).status = text
            return False
        held = self.hub._held.get(self.device_id)
        if held:
            held.status = None
        self.note(status=text)
        await self.send_json(protocol.message("status", text=text))
        return True

    async def send_interpret(self, message: dict) -> None:
        """Tell the device its interpreter mode (an ``interpret`` message from plugin/interpret.py).
        Firmware that doesn't draw the mode ignores it; the translations reach it as replies all the same."""
        self.private = message.get("on") is True
        if self.private:
            self.activity.update(heard="", reply="")
        await self.send_json(message)

    async def refuse_interpreted(self, notice: str = "Interpreter is off. Say it again.") -> None:
        """Answer something sent from interpreter mode while the mode is off here: the device is told
        so, whatever it was waiting for ends, and nothing is done with what it sent."""
        from . import interpret

        await self.send_interpret(interpret.OFF)
        await self.turn_end("", "cancelled")
        await self.send_notice(notice)

    async def send_notice(self, text: str, ttl_s: float = 8) -> None:
        await self.send_json(protocol.message("notice", text=text, ttl_s=ttl_s))

    async def turn_start(self, turn: str) -> None:
        if self.activity.get("state") != "thinking":
            self.note(state="thinking", reply="", status="")
        self.timer.started(turn)
        await self.send_json(protocol.message("turn.start", turn=turn))

    async def turn_end(self, turn: str, outcome: str = "success") -> None:
        held = self.hub._held.get(self.device_id)
        if held:
            held.status = None  # the phrase was about this turn
        out = self._audio_out
        self.note(state="speaking" if out is not None and not out.done.is_set() else "ready", status="")
        await self.send_json(protocol.message("turn.end", turn=turn, outcome=outcome))
        if done := self.timer.ended(turn, outcome):
            log.info("device %s: %s", self.device_id, timing.line(done))

    async def send_pairing(self, code: str, command: str) -> None:
        await self.send_json(protocol.message("pairing", code=code, command=command))

    async def greeting_name(self) -> str | None:
        if not self.paired:
            return None
        try:
            return await asyncio.wait_for(self.hub.delegate.agent_name(self), NAME_LOOKUP_S)
        except Exception:
            log.debug("device %s: optional greeting unavailable", self.device_id, exc_info=True)
            return None

    async def set_paired(self, paired: bool, reason: str | None = None) -> None:
        """``reason`` tells an unpaired device why no pairing code can let it in. A change of reason alone
        is sent too; a bare ``unpaired`` clears the one the device shows."""
        if paired == self.paired and reason == self.unpaired_reason:
            return
        self.paired, self.unpaired_reason = paired, reason
        if paired:
            self.hub.store.confirm(self.device_id)
        extra = {"reason": reason} if reason else {}
        self._pairing_revision += 1
        revision = self._pairing_revision
        name = await self.greeting_name()
        if self.closed or revision != self._pairing_revision:
            return  # a newer decision superseded this one during the lookup
        if name:
            extra["name"] = name  # the welcome's, which an unpaired device didn't get
        await self.send_json(protocol.message("paired" if paired else "unpaired", **extra))
        if not paired:
            self.face_hash = None  # unpaired drops the device's face
            self.thumb_hashes.clear()  # and its thumbnails
        self.update_face()
        if paired:
            self.update_thumbs()

    async def ask(self, prompt_id: str, title: str, text: str, ttl_s: float | None = None) -> None:
        """Show a yes/no question; the answer arrives as ``on_prompt_reply``."""
        await self.send_json(protocol.message("prompt", id=prompt_id, title=title, text=text, ttl_s=ttl_s))

    async def close_prompt(self, prompt_id: str) -> None:
        await self.send_json(protocol.message("prompt.close", id=prompt_id))

    async def ask_choice(self, title: str, options: list[str], timeout: float = 60.0) -> int | None:
        """Show a choice and wait for the answer: the picked option's index, or None when the
        user cancelled. Raises ``ActionError`` when the device cannot take one, is already
        showing one, disconnects or does not answer in time. Like a question, it is sent at
        once and lights a dark screen."""
        limit = self.choice_options
        if not limit:
            raise ActionError(f"{self.name} cannot take a choice on its screen")
        # Checked here, on the hub's loop, with no await before the choice exists: a mode that starts
        # later finds the choice and withdraws it (withdraw_choice), one that started earlier refuses it.
        if self.hub.delegate.interprets(self):
            raise ActionError(f"{self.name} is in interpreter mode and takes no questions; ask in another chat, "
                              "or after the mode has ended")
        if not 2 <= len(options) <= limit:
            raise ActionError(f"{self.name} takes 2 to {limit} options")
        if self._choice is not None:
            raise ActionError(f"{self.name} is already showing a choice")
        choice_id = uuid.uuid4().hex[:12]
        fut = asyncio.get_running_loop().create_future()
        self._choice = (choice_id, len(options), fut)
        try:
            await self.send_json(protocol.message(
                "choice", id=choice_id, title=title, options=list(options), ttl_s=math.ceil(timeout)))
            return await asyncio.wait_for(fut, timeout)
        except asyncio.TimeoutError:
            raise ActionError(f"{self.name} got no answer within {timeout:.0f}s") from None
        finally:
            self._choice = None
            if not fut.done() or fut.cancelled():  # timed out or the wait was cancelled: take it off the screen
                try:
                    await self.send_json(protocol.message("choice.close", id=choice_id))
                except Exception:
                    pass

    async def withdraw_choice(self, why: str) -> None:
        """Take the choice off the screen unanswered; the tool that asked it fails with ``why``. For
        a device that is about to be in other hands (interpreter mode): a tap there must not come
        back as the user's answer."""
        if self._choice is None:
            return
        choice_id, _count, fut = self._choice
        if not fut.done():
            fut.set_exception(ActionError(why))
        try:
            await self.send_json(protocol.message("choice.close", id=choice_id))
        except Exception:
            pass

    async def send_profiles(self, roster: list[dict], offered: "set[str] | None" = None) -> None:
        """The offered profiles changed since the welcome: send the new list (docs/protocol.md#profiles),
        and bring the thumbnails along, new profiles' sent and removed ones' forgotten."""
        self.roster = list(roster)
        self.roster_ids = [str(p["id"]) for p in roster if isinstance(p, dict) and p.get("id")][:MAX_THUMBS]
        self._roster_gen += 1
        self.thumb_hashes = {k: v for k, v in self.thumb_hashes.items() if k in self.roster_ids}
        # A profile offered again gets a fresh try at its picture, even one that failed to load before.
        self._thumb_failed = {k: v for k, v in self._thumb_failed.items() if k in self.roster_ids}
        await self.send_json(protocol.message("profiles", profiles=self.roster))
        self.update_thumbs(offered)

    async def send_profile(self, error: str | None = None) -> None:
        profile, before = self.profile, self.device_profile
        await self.send_json(protocol.message("profile", profile=profile, error=error))
        if error is None:
            self.device_profile = profile
            if profile != before:
                self.face_hash = None  # a device that changes profile drops its face; the same one keeps it
            self.update_face()

    async def find_face(self) -> ProfileFace | None:
        """The face the device should show now; unpaired devices get the mascot (None)."""
        if not self.paired or not self.shows_faces():
            return None
        return await self.hub.delegate.face(self)

    async def welcome_face(self) -> ProfileFace | None | object:
        try:
            return await asyncio.wait_for(self.find_face(), FACE_LOOKUP_S)
        except asyncio.TimeoutError:
            log.warning("device %s: the face lookup took over %.1f s", self.device_id, FACE_LOOKUP_S)
            return _LOOK_UP

    def current(self) -> bool:
        """Still the device's open connection: a reconnect replaces it."""
        return not self.closed and self.hub.sessions.get(self.device_id) is self

    def face_state(self) -> tuple:
        """What decides the face: a face found for another state is not this one's."""
        return self.device_profile, self.profile, self.paired

    def update_face(self, face: ProfileFace | None | object = _LOOK_UP,
                    found_for: tuple | None = None) -> asyncio.Task | None:
        """Bring the device's face up to date, beside the messages: the session's one face operation.
        It is for the state now; a newer one replaces it, and the session's end stops it. ``face`` is
        what find_face() returned when the state was ``found_for``; it is looked up again otherwise."""
        if not self.shows_faces():
            return None
        state = self.face_state()
        if found_for != state or (isinstance(face, ProfileFace) and not face.valid()):
            face = _LOOK_UP
        if self._face_task:
            self._face_task.cancel()
        self._face_task = self.spawn(self._send_face(state, face))
        return self._face_task

    async def _send_face(self, state: tuple, face: ProfileFace | None | object) -> None:
        """Send the face for ``state``, or the mascot, unless the device holds it already."""
        # Switched, (un)paired or replaced since: whatever changed started its own update.
        stale = lambda: (self.face_state() != state or not self.current()  # noqa: E731
                         or isinstance(face, ProfileFace) and not face.valid())
        if stale():
            return
        if face is _LOOK_UP:
            face = await self.find_face()
        digest = face.hash if face else None
        if stale() or digest == self.face_hash:
            return
        try:
            data = await asyncio.to_thread(face.load) if face else None
        except Exception as exc:  # an unreadable picture leaves the mascot, which the device shows now
            log.warning("no face for %s: %s", self.device_id, exc)
            return
        if stale():
            return
        self.face_hash = _UNSURE  # until the last message is out: a cancelled send leaves it unknown
        if isinstance(data, ColourFace):
            stream = self._next_stream()
            bands = {frame: band for frame, band in (("blink", data.blink), ("talk", data.talk)) if band}
            await self.send_json(protocol.message(
                "face.start", stream=stream, profile=state[0], hash=digest, width=data.px, height=data.px,
                format="rgb565", anchors=list(data.anchors),
                **{frame: [y, rows] for frame, (y, rows, _) in bands.items()}))
            await self._send_chunks(protocol.CHANNEL_FACE, stream,
                                    data.rgb565 + b"".join(pixels for *_, pixels in bands.values()))
            await self.send_json(protocol.message("face.end", stream=stream))
        else:
            await self.send_json(protocol.message(
                "face", profile=state[0], hash=digest, bits=base64.b64encode(data).decode() if data else None))
        self.face_hash = digest

    def update_thumbs(self, offered: "set[str] | None" = None) -> asyncio.Task | None:
        """Bring the device's profile thumbnails up to date: each offered profile's, sent only where its
        hash differs from the one the device holds, and a clear where a profile has none any more. One
        pass at a time; a call during one makes it go over the profiles again. ``offered``, when given,
        is the profiles the gateway serves now: a welcome's profile that has since been parked or taken
        off the offer is skipped until the next welcome drops it."""
        if not self.thumb_px or not self.paired or self.closed:
            return None
        if offered is not None:
            self._thumbs_offered = offered
        self._thumbs_dirty = True
        if self._thumb_task is None or self._thumb_task.done():
            self._thumb_task = self.spawn(self._send_thumbs())
        return self._thumb_task

    async def _send_thumbs(self) -> None:
        px = self.thumb_px
        while self._thumbs_dirty and self.current() and self.paired:
            self._thumbs_dirty = False
            for profile in list(self.roster_ids):
                if self._thumbs_dirty or not self.current() or not self.paired:
                    break
                if self._thumbs_offered is not None and profile not in self._thumbs_offered:
                    continue  # parked or no longer offered since the welcome
                digest = None
                try:
                    thumb = await self.hub.delegate.thumb(self, profile)
                except Exception as exc:  # a lookup that failed says nothing: the device keeps what it shows
                    log.debug("thumbnail lookup of %s for %s failed: %s", profile, self.device_id, exc)
                    continue
                try:
                    digest = thumb.hash if thumb else None
                    if digest == self.thumb_hashes.get(profile) or (digest and digest == self._thumb_failed.get(profile)):
                        continue
                    self._thumb_failed.pop(profile, None)
                    if thumb is None:
                        await self.send_json(protocol.message("face.thumb", profile=profile))
                        self.thumb_hashes.pop(profile, None)
                        continue
                    data = await asyncio.to_thread(thumb.load)
                except Exception as exc:  # an unreadable picture leaves what the device shows, once per hash
                    if digest and profile in self.roster_ids:
                        self._thumb_failed[profile] = digest
                    log.warning("no thumbnail of %s for %s: %s", profile, self.device_id, exc)
                    continue
                if len(data) != px * px * 2:
                    if profile in self.roster_ids:
                        self._thumb_failed[profile] = digest
                    log.warning("no thumbnail of %s for %s: %d bytes, not %d", profile, self.device_id, len(data), px * px * 2)
                    continue
                if not self.current() or not self.paired or profile not in self.roster_ids:
                    continue  # gone, or no longer offered while its picture loaded
                gen = self._roster_gen
                self.thumb_hashes.pop(profile, None)  # until the last message is out
                stream = self._next_stream()
                await self.send_json(protocol.message(
                    "face.thumb.start", stream=stream, profile=profile, hash=digest, width=px, height=px,
                    format="rgb565"))
                await self._send_chunks(protocol.CHANNEL_FACE, stream, data)
                await self.send_json(protocol.message("face.thumb.end", stream=stream))
                # An unpaired device dropped it, and the hub forgot it. A `profiles` push during the
                # transfer may have taken the profile away (the device refuses the picture), so only a
                # transfer that ran under one unchanged list counts as delivered.
                if self.paired and gen == self._roster_gen and profile in self.roster_ids:
                    self.thumb_hashes[profile] = digest
                else:
                    self._thumbs_dirty = True  # look again with the list as it is now

    async def show_card(self, title: str, body: str, ttl_s: float = 15, *, items: list[str] | None = None,
                        progress: int | None = None, qr: str | None = None, card_id: str | None = None) -> bool:
        """Show a card. False when it is held until the screen lights up.

        ``items`` (list rows), ``progress`` (0 to 100) and ``qr`` (a code's text) make it a
        structured card, and one with the ``card_id`` of the card on screen updates that card
        in place. A device without ``caps.card`` gets the same content as a plain card
        (``plain_card_body``), and so does a code longer than the device draws."""
        extras = {"items": items or None, "progress": progress, "qr": qr or None, "card_id": card_id or None}
        if self._hold_view(("card", title, body, extras), ttl_s):
            return False
        fields: dict = {}
        limit = self.card_items
        if limit:
            if items:
                fields["items"] = list(items[:limit])
            if progress is not None:
                fields["progress"] = max(0, min(100, int(progress)))
            if qr and len(qr.encode()) <= self.card_qr_bytes:
                fields["qr"] = qr
            elif qr:
                body = plain_card_body(body, qr=qr)
            if card_id:
                fields["id"] = card_id
        else:
            body = plain_card_body(body, (items or [])[:MAX_CARD_ITEMS],
                                   None if progress is None else max(0, min(100, int(progress))), qr)
        await self.send_json(protocol.message("display", title=title, body=body, ttl_s=ttl_s, **fields))
        return True

    def card_shown_as(self, *, items: list[str] | None = None, progress: int | None = None,
                      qr: str | None = None) -> str:
        """How ``show_card`` puts this content on the device: ``card`` (structured), ``text`` (a
        plain card with the same content) or ``qr_as_text`` (structured, the code as its text)."""
        if not (items or progress is not None or qr):
            return "card"
        if not self.card_items:
            return "text"
        return "qr_as_text" if qr and len(qr.encode()) > self.card_qr_bytes else "card"

    async def show_image(self, width: int, height: int, rgb565: bytes, ttl_s: float = 30) -> bool:
        """Show an image. False when it is held until the screen lights up."""
        if self._hold_view(("image", width, height, rgb565), ttl_s):
            return False
        stream = self._next_stream()
        await self.send_json(protocol.message(
            "image.start", stream=stream, width=width, height=height, format="rgb565", ttl_s=ttl_s))
        await self._send_chunks(protocol.CHANNEL_IMAGE, stream, rgb565)
        await self.send_json(protocol.message("image.end", stream=stream))
        return True

    async def _send_chunks(self, channel: int, stream: int, data: bytes) -> None:
        """An image's or a colour face's pixels, in binary frames after their *.start."""
        for seq, off in enumerate(range(0, len(data), IMAGE_CHUNK_BYTES)):
            await self.send_binary(protocol.binary(channel, stream, seq, data[off: off + IMAGE_CHUNK_BYTES]))

    async def send_dashboard(self, dashboard: dict) -> bool:
        """Send a dashboard snapshot if it differs from the last one delivered. False when it
        wasn't sent: unchanged, or held until the screen lights up (only the latest is kept)."""
        self._dashboards += 1
        if self.display_sleeping:
            self.hub._hold(self.device_id).dashboard = dashboard
            return False
        held = self.hub._held.get(self.device_id)
        if held:
            held.dashboard = None  # this one is newer
        if dashboard == self._dashboard_sent:
            return False
        self._dashboard_sent = dashboard
        await self.send_json(dashboard)
        return True

    def _hold_view(self, view: tuple, ttl_s: float) -> bool:
        if not self.display_sleeping:
            held = self.hub._held.get(self.device_id)
            if held:
                held.view = None  # this one replaces it
            return False
        held = self.hub._hold(self.device_id)
        held.view, held.ttl_s, held.held_at = view, ttl_s, time.monotonic()
        return True

    async def screen_woke(self) -> None:
        """Send what was held back while the screen was dark: the latest of each."""
        held = self.hub._held.pop(self.device_id, None)
        if held is None:
            return
        if held.status is not None:
            offered = self._dashboards
            await self.send_status(held.status)
            if self._dashboards != offered:
                held.dashboard = None  # a newer one was offered while the status went out
        # Only to a connection that may get one now: paired, and drawing that dashboard version.
        if held.dashboard is not None and self.paired and self.dashboard_version >= held.dashboard.get("v", 1):
            await self.send_dashboard(held.dashboard)
        if held.view is None:
            return
        ttl_s = held.ttl_s
        if ttl_s and ttl_s > 0:
            # A card or image only lasts so long; what is left of that counts from when it was sent.
            left = ttl_s - (time.monotonic() - held.held_at)
            if left <= 0:
                return
            ttl_s = math.ceil(left)
        if held.view[0] == "card":
            await self.show_card(held.view[1], held.view[2], ttl_s, **held.view[3])
        else:
            await self.show_image(held.view[1], held.view[2], held.view[3], ttl_s)

    def _next_stream(self) -> int:
        self._stream_counter = self._stream_counter % 250 + 1
        return self._stream_counter

    async def open_audio(self, src_rate: int, channels: int = 1, *, turn: str | None = None) -> AudioOut:
        """Start a new outbound audio stream, replacing any that is playing."""
        if self._audio_out and not self._audio_out.done.is_set():
            await self._audio_out.abort()
        out = AudioOut(self, self._next_stream(), src_rate, channels)
        self._audio_out = out
        try:
            await out.start(turn=turn)
        except BaseException:
            # Cancelled or failed while audio.start went out: its pump never started, so nothing
            # else would end the stream, and the speaker would look busy from then on.
            await out.abort()
            raise
        return out

    async def play_pcm(self, pcm: bytes, rate: int, *, turn: str | None = None) -> AudioOut:
        out = await self.open_audio(rate, turn=turn)
        out.write(pcm)
        out.finish()
        return out

    async def stop_audio(self) -> None:
        if self._audio_out:
            await self._audio_out.abort()

    def end_playback(self, outcome: str) -> None:
        """End a gadget_play playback, playing or still waiting for the speaker. One that waits has
        no stream for ``stop_audio`` to abort, and would start once the device was free."""
        if self.playback is not None:
            self.playback.end(outcome)
            self.playback = None

    async def invoke_action(self, name: str, args: dict | None = None, timeout: float = 10.0) -> dict:
        if name not in self.action_names():
            raise ActionError(f"{self.name} has no action {name!r}; available: {', '.join(self.action_names()) or 'none'}")
        action_id = uuid.uuid4().hex[:12]
        fut = asyncio.get_running_loop().create_future()
        self._pending[action_id] = fut
        try:
            await self.send_json(protocol.message("action", id=action_id, name=name, args=args or {}))
            return await asyncio.wait_for(fut, timeout)
        except asyncio.TimeoutError:
            raise ActionError(f"{self.name} did not answer {name!r} within {timeout:.0f}s") from None
        finally:
            self._pending.pop(action_id, None)

    async def request_diag(self, timeout: float = 8.0) -> dict:
        """The device's diagnostics report and recent log: ``{"report": {...}, "log": "..."}``,
        what ``hermes-gadget diag`` reads over USB. Raises ActionError when the device doesn't
        answer in time, as firmware older than the ``diag`` message doesn't."""
        diag_id = uuid.uuid4().hex[:12]
        fut = asyncio.get_running_loop().create_future()
        self._pending[diag_id] = fut
        try:
            await self.send_json(protocol.message("diag", id=diag_id))
            return await asyncio.wait_for(fut, timeout)
        except asyncio.TimeoutError:
            raise ActionError(f"{self.name} did not send a diagnostics report within {timeout:.0f}s. "
                              "Its firmware may be too old; update it, or save the report over USB "
                              "with hermes-gadget diag.") from None
        finally:
            self._pending.pop(diag_id, None)

    async def update_firmware(self, image, progress=None) -> str:
        """Install a firmware image (the bytes of ``firmware.bin`` or an HGIMG1 image, or an ``ota.FirmwareImage``).

        Returns the version the device installed; it then restarts and reconnects.
        Raises ``ota.UpdateError`` when the image doesn't suit the device or the device refuses it.
        """
        from . import ota

        img = image if isinstance(image, ota.FirmwareImage) else ota.inspect_image(image)
        ota.check_for(img, self)
        key = self.hub.store.key_for(self.device_id)
        if key is None:
            raise ota.UpdateError("not_enrolled", f"{self.device_id} has no enrolled key")
        return await ota.send_update(self, img, key, progress=progress)

    async def close(self, reason: str = "") -> None:
        try:
            await self._ws.close(1000, reason[:100])
        except Exception:
            pass

    def spawn(self, coro) -> asyncio.Task:
        """Run work for this device; :meth:`DeviceHub.stop` cancels whatever is still running."""
        task = asyncio.create_task(coro)
        self._tasks.add(task)
        self.hub._tasks.add(task)
        task.add_done_callback(self._task_done)
        return task

    def _task_done(self, task: asyncio.Task) -> None:
        self._tasks.discard(task)
        self.hub._tasks.discard(task)
        if not task.cancelled() and task.exception() is not None:
            log.warning("[%s] handler failed: %s", self.device_id, task.exception())

    def _shutdown(self) -> None:
        self.closed = True
        if self._face_task:
            self._face_task.cancel()
        if self._thumb_task:
            self._thumb_task.cancel()
        waiting = list(self._pending.values()) + ([self._choice[2]] if self._choice else [])
        for fut in waiting:
            if not fut.done():
                fut.set_exception(ActionError(f"{self.name} disconnected"))
        if self._ota_inbox is not None:
            self._ota_inbox.put_nowait(
                protocol.message("ota.error", code="disconnected", message=f"{self.name} disconnected"))
        out = self._audio_out
        if out is not None and out.playing:
            # Still being sent, or sent and still in the device's buffer: the device won't play the rest.
            # A pump cancelled before it starts never reaches its finally either, so whoever waits on
            # this stream (a device's speech queue) would wait forever without done.
            out.failed = True
            out.done.set()
        if out is not None and out._task:
            out._task.cancel()
        self.end_playback("the device disconnected")  # its source (a download, ffmpeg) ends with the connection

    # -- description ----------------------------------------------------------------

    def describe(self) -> dict:
        disp = self.display
        return {
            "device_id": self.device_id,
            "name": self.name,
            "board": self.board,
            "firmware": self.firmware,
            "paired": self.paired,
            "profile": self.profile,
            "connected_for_s": int(time.time() - self.connected_at),
            "screen": {k: disp[k] for k in ("width", "height", "text_cols", "text_rows") if k in disp} or None,
            "speaker": self.has_speaker,
            "microphone": isinstance(self.caps.get("mic"), dict),
            "inputs": self.caps.get("inputs") or [],
            "actions": [
                {"name": a["name"], "description": a.get("description", ""), "params": a.get("params") or {}}
                for a in self.actions
            ],
            "sensors": self.sensors,
            "sensors_age_s": int(time.time() - self.sensors_at) if self.sensors_at else None,
            "display_sleeping": self.display_sleeping,
        }

    def prompt_context(self) -> str:
        """Stable per-device context for the model (only changes if the device does)."""
        parts = [f'The user is speaking through the gadget "{self.name}" (board {self.board}, id {self.device_id}). '
                 'That is the device\'s name, not yours: keep your own name and identity.']
        disp = self.display
        if disp.get("text_cols") and disp.get("text_rows"):
            parts.append(
                f"Its screen shows about {disp['text_rows']} lines of {disp['text_cols']} characters; "
                "longer replies must be scrolled.")
        parts.append("Replies are also spoken aloud by its speaker." if self.has_speaker
                     else "It has no speaker; replies are only shown on screen.")
        if self.actions:
            names = ", ".join(sorted(self.action_names()))
            parts.append(f"Device actions you can invoke with the gadget_action tool: {names}.")
        return " ".join(parts)


class DeviceHub:
    def __init__(
        self,
        store: DeviceStore,
        delegate: HubDelegate,
        *,
        host: str = "0.0.0.0",
        port: int = 8765,
        path: str = "/gadget",
        access_token: str | None = None,
        heartbeat_s: int = 20,
        ssl_context=None,
        max_utterance_s: float = 60.0,
        opus_bitrate: int = 24000,
        mic_opus: bool = True,
    ):
        self.store = store
        self.delegate = delegate
        self.host, self.port, self.path = host, port, "/" + path.strip("/")
        self.access_token = access_token or None
        self.heartbeat_s = max(5, int(heartbeat_s))
        self.ssl_context = ssl_context
        self.max_utterance_s = max_utterance_s
        self.opus_bitrate = max(0, int(opus_bitrate))  # 0 = always PCM16
        self.mic_opus = mic_opus  # recordings as Opus from devices that offer it
        self.sessions: dict[str, DeviceSession] = {}
        self.loop: asyncio.AbstractEventLoop | None = None
        self._server = None
        self._tasks: set[asyncio.Task] = set()  # DeviceSession.spawn, including devices already gone
        # Held back while a screen is dark, by device id: kept across reconnects.
        self._held: dict[str, _Held] = {}

    def _hold(self, device_id: str) -> _Held:
        return self._held.setdefault(device_id, _Held())

    # -- lifecycle -------------------------------------------------------------------

    async def start(self) -> None:
        from websockets.asyncio.server import serve

        self.loop = asyncio.get_running_loop()
        self._server = await serve(
            self._handle, self.host, self.port,
            subprotocols=[protocol.SUBPROTOCOL],
            process_request=self._check_request,
            ping_interval=None,  # the protocol has its own heartbeat the firmware can see
            close_timeout=3,
            max_size=MAX_FRAME_BYTES,
            ssl=self.ssl_context,
        )
        log.info("gadget hub listening on %s://%s:%s%s", "wss" if self.ssl_context else "ws",
                 self.host, self.bound_port, self.path)

    @property
    def bound_port(self) -> int:
        if self._server and self._server.sockets:
            return int(self._server.sockets[0].getsockname()[1])
        return self.port

    @property
    def running(self) -> bool:
        return self._server is not None

    async def stop(self) -> None:
        await asyncio.gather(*(s.close("server stopping") for s in list(self.sessions.values())),
                             return_exceptions=True)
        if self._server is not None:
            self._server.close()
            await self._server.wait_closed()
            self._server = None
        # A reply still streaming or a reminder still waiting ends with the server.
        tasks = [task for task in self._tasks if task is not asyncio.current_task()]
        for task in tasks:
            task.cancel()
        await asyncio.gather(*tasks, return_exceptions=True)

    def get(self, device_id: str) -> DeviceSession | None:
        return self.sessions.get(device_id)

    def find(self, ref: str | None) -> DeviceSession | None:
        """Look a device up by id or (case-insensitive) name."""
        if not ref:
            return None
        if ref in self.sessions:
            return self.sessions[ref]
        wanted = ref.strip().lower()
        matches = [s for s in self.sessions.values() if s.name.lower() == wanted]
        return matches[0] if len(matches) == 1 else None

    # -- connection handling -----------------------------------------------------------

    def _check_request(self, connection, request):
        if request.path.split("?", 1)[0].rstrip("/") != self.path.rstrip("/"):
            return connection.respond(404, "Not a Hermes gadget endpoint\n")
        return None

    @staticmethod
    def _address(ws) -> str:
        try:
            return str(ws.remote_address[0])
        except (AttributeError, IndexError, TypeError):
            return ""

    async def _recv_json(self, ws, timeout: float) -> dict:
        try:
            raw = await asyncio.wait_for(ws.recv(), timeout)
        except asyncio.TimeoutError:
            raise Rejected("timeout", "handshake timed out") from None
        if isinstance(raw, bytes):
            raise Rejected("protocol", "expected a JSON frame during the handshake")
        try:
            msg = json.loads(raw)
        except ValueError:
            raise Rejected("protocol", "malformed JSON") from None
        if not isinstance(msg, dict):
            raise Rejected("protocol", "expected a JSON object")
        return msg

    async def _authenticate(self, ws) -> dict:
        hello = await self._recv_json(ws, HANDSHAKE_TIMEOUT_S)
        if hello.get("type") != "hello":
            raise Rejected("protocol", "expected hello")
        if hello.get("proto") != protocol.VERSION:
            raise Rejected("protocol", f"unsupported protocol version {hello.get('proto')!r}; server speaks {protocol.VERSION}")
        device_id = hello.get("device_id")
        if not isinstance(device_id, str) or not protocol.DEVICE_ID_RE.match(device_id):
            raise Rejected("protocol", "invalid device_id")
        if self.access_token and not secrets.compare_digest(str(hello.get("token") or ""), self.access_token):
            raise Rejected("bad_token", "access token missing or wrong")

        nonce = base64.b64encode(secrets.token_bytes(16)).decode()
        known = self.store.key_for(device_id)
        await ws.send(json.dumps(protocol.message("challenge", nonce=nonce, enrolled=known is not None)))
        auth = await self._recv_json(ws, HANDSHAKE_TIMEOUT_S)
        if auth.get("type") != "auth":
            raise Rejected("protocol", "expected auth")
        if known is not None:
            if not protocol.verify_mac(known, device_id, nonce, str(auth.get("mac") or "")):
                raise Rejected(
                    "auth_failed",
                    f"device key does not match the enrolled key; on the Hermes host run "
                    f"'hermes gadget forget {device_id}' to re-enroll")
        else:
            key = protocol.decode_key(str(auth.get("key") or ""))
            if key is None or protocol.device_id_for_key(key) != device_id:
                raise Rejected("auth_failed", "enrollment key does not match device_id")
            # Anyone who reaches the port can enroll; pairing is what admits them. Until
            # then a device is pending, and only so many may wait at once.
            address = self._address(ws)
            pending = self.store.pending()
            if len(pending) >= MAX_PENDING_DEVICES:
                raise Rejected("busy", f"{len(pending)} devices are already waiting to be paired; approve or "
                                       "forget some first (hermes gadget devices)")
            if sum(1 for rec in pending.values() if rec.get("address") == address) >= MAX_PENDING_PER_ADDRESS:
                raise Rejected("busy", f"{address} already has {MAX_PENDING_PER_ADDRESS} devices waiting to be paired")
            self.store.enroll(device_id, key, name=str(hello.get("name") or ""), board=str(hello.get("board") or ""),
                              address=address)
            log.info("enrolled new device %s (%s) from %s", device_id, hello.get("name"), address)
        self.store.touch(device_id, name=str(hello.get("name") or ""), board=str(hello.get("board") or ""),
                         firmware=str(hello.get("firmware") or "")[:32])
        return hello

    async def _handle(self, ws) -> None:
        session: DeviceSession | None = None
        heartbeat: asyncio.Task | None = None
        try:
            try:
                hello = await self._authenticate(ws)
            except Rejected as r:
                log.warning("rejected device connection: %s", r.message)
                await ws.send(json.dumps(protocol.message("error", code=r.code, message=r.message)))
                await ws.close(1008, r.code)
                return

            session = DeviceSession(self, ws, hello)
            previous = self.sessions.get(session.device_id)
            self.sessions[session.device_id] = session
            if previous is not None:
                # A newer connection from the same device means the old one is gone (it rebooted, or
                # moved networks). Its close handshake waits on a peer that may never answer, until
                # TCP gives up or the close times out; the welcome mustn't wait for that.
                previous.spawn(previous.close("replaced by a newer connection"))
            session.paired = bool(await self.delegate.is_paired(session))
            if session.paired:
                self.store.confirm(session.device_id)
            roster = self.delegate.profiles(session) if session.caps.get("profiles") is True else []
            if roster:
                wanted = hello.get("profile")
                if isinstance(wanted, str) and wanted and wanted != session.profile:
                    await self.delegate.select_profile(session, wanted)  # a refusal leaves "default"
            named = hello.get("profile")
            named = named if isinstance(named, str) and named else "default"
            session.device_profile = session.profile if roster else named
            # The welcome keeps the face the device holds only if it is the profile's face now. Finding
            # its hash reads a file; a lookup that stalls counts as unknown, and is done again below.
            looked_up = session.face_state()
            face, name = await asyncio.gather(session.welcome_face(), session.greeting_name())
            if not session.current():
                return
            if session.face_state() != looked_up:  # unpaired meanwhile, say: that face is not for now
                face, name = _LOOK_UP, None
            # Built after the awaits, so it says what holds now (pairing can change meanwhile).
            welcome = dict(session=session.session_id, paired=session.paired, heartbeat_s=self.heartbeat_s,
                           server="hermes", proto=protocol.VERSION)
            language = self.delegate.language(session)
            if language:
                welcome["language"] = language
            if name and session.paired:
                welcome["name"] = name
            if roster:
                welcome.update(profile=session.profile, profiles=roster)
                session.roster = list(roster)
                session.roster_ids = [str(p["id"]) for p in roster if isinstance(p, dict) and p.get("id")][:MAX_THUMBS]
            if (isinstance(face, ProfileFace) and session.paired and hello.get("face") == face.hash
                    and session.device_profile == named and face.valid()):
                welcome["face"] = face.hash
            if self.mic_opus and "opus" in session.mic_formats and opus.available():
                welcome["mic"] = {"format": "opus"}
            await session.send_json(protocol.message("welcome", **welcome))
            session.welcomed = True
            session.unpaired_reason = None  # the welcome clears it on the device; on_ready sends it again
            session.face_hash = welcome.get("face")  # the welcome keeps that face, or drops the device's
            session.update_face(face, looked_up)  # after the welcome's send, which may let the state change
            face = None  # the task has it; an avatar's picture goes with the task
            # The welcome keeps the device's thumbnails of offered profiles, and only while it is paired.
            session.thumb_hashes = {k: v for k, v in session.thumb_hashes.items()
                                    if session.paired and k in session.roster_ids}
            session.update_thumbs()
            log.info("device %s (%s) online, paired=%s", session.device_id, session.name, session.paired)
            await self.delegate.on_ready(session)
            if not session.display_sleeping:
                session.spawn(session.screen_woke())  # lit again after a reconnect
            heartbeat = asyncio.create_task(self._heartbeat(session))

            async for raw in ws:
                session.last_rx = time.monotonic()
                if isinstance(raw, bytes):
                    self._on_binary(session, raw)
                else:
                    await self._on_text(session, raw)
        except Exception as exc:
            from websockets.exceptions import ConnectionClosed

            if not isinstance(exc, ConnectionClosed):
                log.exception("device connection failed: %s", exc)
        finally:
            if heartbeat:
                heartbeat.cancel()
            if session is not None:
                session._shutdown()
                if session._face_task:
                    await asyncio.gather(session._face_task, return_exceptions=True)
                if self.sessions.get(session.device_id) is session:
                    del self.sessions[session.device_id]
                log.info("device %s offline", session.device_id)
                try:
                    await self.delegate.on_disconnect(session)
                except Exception:
                    log.exception("on_disconnect failed")

    async def _heartbeat(self, session: DeviceSession) -> None:
        while True:
            await asyncio.sleep(self.heartbeat_s)
            if time.monotonic() - session.last_rx > 3 * self.heartbeat_s:
                log.info("device %s silent; closing", session.device_id)
                await session.close("heartbeat timeout")
                return
            try:
                await session.send_json(protocol.message("ping", ts=int(time.time() * 1000)))
            except Exception:
                return

    # -- inbound ---------------------------------------------------------------------------

    async def _on_text(self, session: DeviceSession, raw: str) -> None:
        try:
            msg = json.loads(raw)
        except ValueError:
            log.debug("[%s] malformed frame", session.device_id)
            return
        if not isinstance(msg, dict):
            return
        handler = self._routes.get(str(msg.get("type")))
        if handler is None:
            log.debug("[%s] ignoring %r", session.device_id, msg.get("type"))
            return
        await handler(self, session, msg)

    async def _h_text(self, session: DeviceSession, msg: dict) -> None:
        text = str(msg.get("text") or "").strip()
        if text and msg.get("interpret") is True:  # typed in interpreter mode
            _note(session, state="thinking", heard="", reply="", status="")
            session.spawn(self.delegate.on_interpret_text(session, str(msg.get("id") or ""), text[:4000]))
        elif text:
            _note(session, state="thinking", heard=text[:4000], reply="", status="")
            if not text.startswith("/"):  # a command isn't a turn worth timing
                _timer(session).request("text")
            session.spawn(self.delegate.on_text(session, str(msg.get("id") or ""), text[:4000]))

    async def _h_audio_start(self, session: DeviceSession, msg: dict) -> None:
        # The device stops its speaker to record, whatever becomes of the recording: stop sending
        # it a stream it no longer plays.
        session.end_playback("interrupted")
        await session.stop_audio()
        _timer(session).drop()  # the turn before is being talked over
        fmt = msg.get("format", "pcm16")
        rate = int(msg.get("rate") or 16000)
        if not 4000 <= rate <= 48000:
            await session.send_notice(f"Unsupported sample rate {rate}")
            return
        decoder = None
        if fmt == "opus" and opus.available():
            try:
                decoder = opus.Decoder(rate)
            except (RuntimeError, ValueError) as exc:
                log.warning("device %s: %s", session.device_id, exc)
        if fmt != "pcm16" and decoder is None:
            await session.send_notice(f"Unsupported audio format {fmt!r}")
            return
        session._upload = _Upload(
            id=str(msg.get("id") or ""), stream=int(msg.get("stream") or 0), rate=rate, started=time.monotonic(),
            decoder=decoder, interpret=msg.get("interpret") is True)
        _note(session, state="listening", heard="", reply="", status="")
        resent = msg.get("resent")
        if isinstance(resent, int) and resent > 0:
            session._upload.resent = True
            # Recorded through a lost connection and sent whole now, as fast as the link takes it.
            log.info("device %s: recording %s sent again after a lost connection (%s ms after it began)",
                     session.device_id, session._upload.id, msg.get("age_ms"))
        self.delegate.on_recording_start(session, rate, not (session._upload.interpret or session._upload.resent))

    def _on_binary(self, session: DeviceSession, data: bytes) -> None:
        frame = protocol.parse_binary(data)
        up = session._upload
        if frame is None or frame.channel != protocol.CHANNEL_AUDIO or up is None or frame.stream != up.stream:
            return
        if frame.seq != up.next_seq & 0xFFFF:
            up.gaps += 1
        up.next_seq = frame.seq + 1
        limit = int(self.max_utterance_s * up.rate * 2)
        room = limit - len(up.pcm)
        if room <= 0:
            up.truncated = True
            return
        payload = frame.payload
        if up.decoder is not None:
            try:
                payload = up.decoder.decode(payload)
            except ValueError:
                up.undecoded += 1
                return
        up.pcm += payload[:room]
        self.delegate.on_recording_audio(session, payload[:room])

    async def _h_audio_end(self, session: DeviceSession, msg: dict) -> None:
        up = session._upload
        session._upload = None
        if up is not None and int(msg.get("stream") or 0) != up.stream:
            up = None  # an end for a stream this session never started still settles the device
        if up is not None and up.gaps:
            log.debug("[%s] utterance had %d sequence gaps", session.device_id, up.gaps)
        if up is not None and up.undecoded:
            log.warning("device %s: %d frames of recording %s were not Opus", session.device_id, up.undecoded, up.id)
        seconds = audio.duration_s(bytes(up.pcm), up.rate) if up is not None else 0.0
        if up is None or seconds < MIN_UTTERANCE_S:
            self.delegate.on_recording_drop(session)
            # An empty-id turn.end settles the device; without it the device waits on "Sending..." for minutes.
            await session.send_notice(short_utterance_notice(session))
            await session.turn_end("", outcome="cancelled")
            return
        wav = audio.wav_bytes(bytes(up.pcm), up.rate)
        _note(session, state="thinking")
        if not up.interpret:
            upload = None if up.resent else time.monotonic() - up.started
            _timer(session).request("voice", spoke=seconds, upload=upload)
        handler = self.delegate.on_interpret_utterance if up.interpret else self.delegate.on_utterance
        session.spawn(handler(session, up.id, wav, seconds))

    async def _h_audio_cancel(self, session: DeviceSession, msg: dict) -> None:
        session._upload = None
        self.delegate.on_recording_drop(session)
        _note(session, state="ready")

    async def _h_cancel(self, session: DeviceSession, msg: dict) -> None:
        session.end_playback("interrupted")
        await session.stop_audio()
        session.spawn(self.delegate.on_cancel(session))

    async def _h_session_new(self, session: DeviceSession, msg: dict) -> None:
        session.end_playback("interrupted")
        await session.stop_audio()
        session.spawn(self.delegate.on_new_session(session))

    async def _h_interpret_flip(self, session: DeviceSession, msg: dict) -> None:
        session.spawn(self.delegate.on_interpret_flip(session))

    async def _h_interpret_stop(self, session: DeviceSession, msg: dict) -> None:
        await session.stop_audio()
        session.spawn(self.delegate.on_interpret_stop(session))

    async def _h_prompt_reply(self, session: DeviceSession, msg: dict) -> None:
        prompt_id = str(msg.get("id") or "")[:64]
        answer = msg.get("answer")
        if self.delegate.interprets(session):
            return  # whoever holds a gadget that interprets answers nothing
        if prompt_id and answer in ("yes", "no"):
            session.spawn(self.delegate.on_prompt_reply(session, prompt_id, answer == "yes"))

    async def _h_choice_reply(self, session: DeviceSession, msg: dict) -> None:
        if session._choice is None:
            return
        if self.delegate.interprets(session):
            return  # a tap in interpreter mode is not the user's answer: the choice stays unanswered
        choice_id, count, fut = session._choice
        if fut.done() or str(msg.get("id") or "") != choice_id:
            return
        index = msg.get("index")
        if msg.get("cancelled") is True:
            fut.set_result(None)
        elif isinstance(index, int) and not isinstance(index, bool) and 0 <= index < count:
            fut.set_result(index)

    async def _h_action_result(self, session: DeviceSession, msg: dict) -> None:
        fut = session._pending.get(str(msg.get("id") or ""))
        if fut is None or fut.done():
            return
        if msg.get("ok"):
            fut.set_result(msg.get("result") if isinstance(msg.get("result"), dict) else {"value": msg.get("result")})
        else:
            fut.set_exception(ActionError(str(msg.get("error") or "action failed")))

    async def _h_diag(self, session: DeviceSession, msg: dict) -> None:
        fut = session._pending.get(str(msg.get("id") or ""))
        if fut is None or fut.done():
            return
        report = msg.get("report")
        log_text = msg.get("log")
        fut.set_result({"report": report if isinstance(report, dict) else {},
                        "log": log_text if isinstance(log_text, str) else ""})

    async def _h_state(self, session: DeviceSession, msg: dict) -> None:
        sleeping = msg.get("display_sleeping")
        if isinstance(sleeping, bool) and sleeping != session.display_sleeping:
            session.display_sleeping = sleeping
            log.debug("[%s] screen %s", session.device_id, "dark" if sleeping else "lit")
            if not sleeping:
                # Off the receive loop: a held image takes a while to send.
                session.spawn(session.screen_woke())
        sensors = msg.get("sensors")
        if isinstance(sensors, dict):
            session.sensors.update(sensors)
            session.sensors_at = time.time()
            await self.delegate.on_state(session, dict(session.sensors))

    async def _h_event(self, session: DeviceSession, msg: dict) -> None:
        name = str(msg.get("name") or "").strip()[:64]
        if name:
            session.spawn(self.delegate.on_event(session, name, msg.get("data"), bool(msg.get("notify"))))

    async def _h_ping(self, session: DeviceSession, msg: dict) -> None:
        await session.send_json(protocol.message("pong", ts=msg.get("ts")))

    async def _h_pong(self, session: DeviceSession, msg: dict) -> None:
        pass  # last_rx already refreshed

    async def _h_ota(self, session: DeviceSession, msg: dict) -> None:
        if session._ota_inbox is not None:
            session._ota_inbox.put_nowait(msg)

    async def _h_profile_select(self, session: DeviceSession, msg: dict) -> None:
        wanted = msg.get("profile")
        error = await self.delegate.select_profile(session, wanted) if isinstance(wanted, str) and wanted else "unknown"
        await session.send_profile(error)

    _routes = {
        "text": _h_text,
        "audio.start": _h_audio_start,
        "audio.end": _h_audio_end,
        "audio.cancel": _h_audio_cancel,
        "cancel": _h_cancel,
        "session.new": _h_session_new,
        "interpret.flip": _h_interpret_flip,
        "interpret.stop": _h_interpret_stop,
        "prompt.reply": _h_prompt_reply,
        "choice.reply": _h_choice_reply,
        "action.result": _h_action_result,
        "diag": _h_diag,
        "state": _h_state,
        "event": _h_event,
        "ping": _h_ping,
        "pong": _h_pong,
        "ota.ready": _h_ota,
        "ota.ack": _h_ota,
        "ota.done": _h_ota,
        "ota.error": _h_ota,
        "profile.select": _h_profile_select,
    }
