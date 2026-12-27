"""Live voice: a gadget talks with a speech-to-speech model, and Hermes answers what needs answering.

Opt-in (``platforms.gadget.extra.live``, docs/live-voice.md). The device's side does not change: it
records, uploads and plays as always. What changes is who listens and speaks. The recording is passed
on while it is spoken, the model's voice comes back as it is generated, and a request that needs
Hermes (its memory, tools and profile) becomes an ordinary Hermes turn whose answer the model speaks.

Two parts:

- ``Provider``/``Link``: one speech service's connection. ``OpenAIProvider`` is the only one.
- ``Conversation``: one device's live conversation over a Link, in turns the device understands.

A conversation that can't go on returns False or calls ``Host.live_fallback``: the hub still has the
whole recording, and the turn goes the ordinary way.
"""

from __future__ import annotations

import asyncio
import base64
import json
import logging
import time
import uuid
from collections import deque
from dataclasses import dataclass, field
from typing import Any, AsyncIterator, Awaitable, Callable, Optional, Protocol

from . import audio, textfmt

log = logging.getLogger(__name__)

FRAME_MS = 40
CONNECT_S = 6.0            # to connect and start the session; the user waits for at most this before the fallback
REPLY_END_S = 1.2          # this long without audible speech ends the reply
NO_REPLY_S = 12.0          # a model silent this long after the user spoke isn't going to answer
SETTLE_S = 0.4             # a transcript that stood still this long is complete
SETTLE_MAX_S = 2.0
ASK_TIMEOUT_S = 900.0      # one Hermes turn, which may wait for an approval
CLOSE_S = 15.0             # the service's final usage may take this long after session.close
OUTPUT_RMS = 120           # quieter output is a pause, not speech
MIC_RMS = 300              # louder microphone audio is the user talking over the reply
MAX_RESULT_CHARS = 1500    # one append takes 500 tokens; this stays under it in most languages
MAX_RESULT_PARTS = 6       # nobody wants to hear more; the rest is on the screen
HISTORY = 24               # messages kept for the next session
HISTORY_CHARS = 600
MIC_BUFFER_S = 90          # recorded audio waiting for the connection
CONTEXT = 8                # messages Hermes has not seen that go with a request
RETRY_S = 30.0             # after a failed connection, recordings go the ordinary way for this long

DEFAULT_MODEL = "gpt-live-1.2"
DEFAULT_IDLE_S = 60.0

INSTRUCTIONS = """\
You are the voice of Hermes, the user's personal assistant, on a small device called "{name}".
Speak the user's language. Be brief and natural: one to three short sentences unless asked for more.
You handle the conversation itself: greetings, small talk, asking the user to repeat or clarify.
Delegate everything else to the backend, which is Hermes: questions about the user, their plans, files,
messages or home, anything it should remember, anything current or factual that matters, and every action.
Never say something was done, saved or sent unless the backend reported it. Never invent the user's data.
When a backend result arrives, say it plainly. Don't read out links, code or formatting; the device's
screen shows the text. If the backend asks the user a question, ask it, and delegate the answer."""


# --- configuration ----------------------------------------------------------------------------------


@dataclass(frozen=True)
class Config:
    provider: str = "openai"
    model: str = DEFAULT_MODEL
    api_key: str = field(default="", repr=False)
    key_name: str = "OPENAI_API_KEY"
    voice: str = ""
    idle_s: float = DEFAULT_IDLE_S
    devices: frozenset[str] = frozenset()  # ids or names; empty: every gadget
    url: str = ""


def parse(raw: Any, secret: Callable[[str], Optional[str]]) -> Optional[Config]:
    """The ``live`` setting, or None when it is absent or off. ValueError says what is wrong with it."""
    if raw in (None, False, ""):
        return None
    if raw is True:
        raw = {}
    if not isinstance(raw, dict):
        raise ValueError("live must be a mapping, such as {provider: openai}")
    if raw.get("enabled") is False:
        return None
    provider = str(raw.get("provider") or "openai").strip().lower()
    if provider not in PROVIDERS:
        raise ValueError(f"live.provider {provider!r} is not known (use: {', '.join(PROVIDERS)})")
    key_name = str(raw.get("api_key_env") or "OPENAI_API_KEY").strip()
    devices = raw.get("devices")
    if isinstance(devices, str):
        devices = [devices]
    if devices is not None and not isinstance(devices, list):
        raise ValueError("live.devices must be a list of gadget names or ids")
    try:
        idle = float(raw.get("idle_timeout_s") if raw.get("idle_timeout_s") is not None else DEFAULT_IDLE_S)
    except (TypeError, ValueError):
        raise ValueError("live.idle_timeout_s must be a number of seconds") from None
    if not 5 <= idle <= 600:
        raise ValueError("live.idle_timeout_s must be between 5 and 600")
    return Config(provider=provider, model=str(raw.get("model") or DEFAULT_MODEL).strip(), key_name=key_name,
                  api_key=(secret(key_name) or "").strip(), voice=str(raw.get("voice") or "").strip(), idle_s=idle,
                  url=str(raw.get("url") or "").strip(), devices=frozenset(str(d).strip().lower() for d in devices or [] if str(d).strip()))


# --- the speech service -----------------------------------------------------------------------------


@dataclass
class Event:
    """What a service said. ``kind``: ``audio`` (pcm), ``heard`` and ``said`` (transcript text as it
    comes), ``ask`` (id: it wants Hermes), ``error`` (text)."""
    kind: str
    pcm: bytes = b""
    text: str = ""
    id: str = ""


class Link(Protocol):
    """An open session with a speech service. Audio is mono PCM16 at ``rate`` both ways."""

    rate: int

    async def send_audio(self, pcm: bytes) -> None: ...
    async def answer(self, ask_id: str, text: str, quiet: bool = False) -> None:
        """The result of an ``ask``, for the model to say; ``quiet``: only to know."""
    async def hush(self) -> None:
        """Stop talking and wait for the user."""
    def events(self) -> AsyncIterator[Event]:
        """Ends when the session does."""
    async def close(self) -> None: ...


class Provider(Protocol):
    async def open(self, *, rate: int, instructions: str, history: list[tuple[str, str]]) -> Link: ...


class LiveError(Exception):
    """The service refused or failed; the text is fit for the log."""


class OpenAIProvider:
    """GPT-Live over a WebSocket. Requests are delegated to us (``delegation: client``), so its backend
    is Hermes and no OpenAI tool or reasoning model runs."""

    URL = "wss://api.openai.com/v1/live/sessions"

    def __init__(self, config: Config):
        self.config = config

    async def open(self, *, rate: int, instructions: str, history: list[tuple[str, str]]) -> "OpenAILink":
        from websockets.asyncio.client import connect

        try:
            ws = await connect(self.config.url or self.URL, max_size=8 * 1024 * 1024, open_timeout=CONNECT_S,
                               additional_headers={"Authorization": f"Bearer {self.config.api_key}"})
        except Exception as exc:
            raise LiveError(_connect_error(exc)) from exc
        session: dict[str, Any] = {
            "model": self.config.model,
            "instructions": instructions,
            "audio": {"format": {"type": "audio/pcm", "rate": rate}},
            "delegation": {"type": "client"},
        }
        if self.config.voice:
            session["audio"]["output"] = {"voice": self.config.voice}
        if history:
            session["input"] = [{"type": "message", "role": role, "content": [
                {"type": "output_text" if role == "assistant" else "input_text", "text": text}]}
                for role, text in history]
        link = OpenAILink(ws, rate)
        try:
            await link.send("session.start", session=session)
            while True:  # nothing may be sent before session.started
                event = json.loads(await ws.recv())
                if event.get("type") == "session.started":
                    return link
                if event.get("type") == "error":
                    raise LiveError(_error_text(event))
                if event.get("type") == "session.closed":
                    raise LiveError(f"the session was closed: {event.get('reason')}")
        except BaseException as exc:
            ws.transport.abort() if isinstance(exc, asyncio.CancelledError) else await ws.close()
            if isinstance(exc, (LiveError, asyncio.CancelledError)):
                raise
            raise LiveError(_connect_error(exc)) from exc


def _connect_error(exc: BaseException) -> str:
    status = getattr(getattr(exc, "response", None), "status_code", None)
    if status in (401, 403):
        return f"the API key was refused (HTTP {status})"
    if status:
        return f"HTTP {status}"
    return f"{type(exc).__name__}: {exc}" if str(exc) else type(exc).__name__


def _error_text(event: dict) -> str:
    err = event.get("error")
    err = err if isinstance(err, dict) else {}
    return f"{err.get('code') or 'error'}: {err.get('message') or 'no message'}"


class OpenAILink:
    def __init__(self, ws, rate: int):
        self._ws, self.rate = ws, rate
        self._n = 0
        self._closed = asyncio.Event()  # session.closed came, or the connection ended
        self._reading = False
        self.seconds: float | None = None  # billed so far, as the service last said

    async def send(self, type_: str, **fields: Any) -> None:
        self._n += 1
        await self._ws.send(json.dumps({"type": type_, "event_id": f"g{self._n}", **fields}, separators=(",", ":")))

    async def send_audio(self, pcm: bytes) -> None:
        await self._ws.send(json.dumps(
            {"type": "session.input_audio.append", "audio": base64.b64encode(pcm).decode()}, separators=(",", ":")))

    async def answer(self, ask_id: str, text: str, quiet: bool = False) -> None:
        kind = "session.thinking.append" if quiet else "session.commentary.append"
        for part in split_result(text):
            await self.send(kind, delegation_id=ask_id, content=part)

    async def hush(self) -> None:
        await self.send("session.instructions.append", delegation_id=None,
                        content="The user cancelled. Stop speaking now, drop that request, and wait silently "
                                "until the user speaks again.")

    async def events(self) -> AsyncIterator[Event]:
        self._reading = True
        try:
            async for raw in self._ws:
                try:
                    msg = json.loads(raw)
                except ValueError:
                    continue
                if not isinstance(msg, dict):
                    continue
                kind = msg.get("type")
                if kind == "session.output_audio.delta":
                    try:
                        yield Event("audio", pcm=base64.b64decode(msg.get("delta") or ""))
                    except ValueError:
                        continue
                elif kind == "session.input_transcript.delta":
                    yield Event("heard", text=str(msg.get("delta") or ""))
                elif kind == "session.output_transcript.delta":
                    yield Event("said", text=str(msg.get("delta") or ""))
                elif kind == "session.delegation.created":
                    delegation = msg.get("delegation")
                    if isinstance(delegation, dict) and delegation.get("id"):
                        yield Event("ask", id=str(delegation["id"]))
                elif kind in ("session.usage.updated", "session.closed"):
                    usage = msg.get("usage")
                    if isinstance(usage, dict) and isinstance(usage.get("seconds"), (int, float)):
                        self.seconds = float(usage["seconds"])
                    if kind == "session.closed":
                        return
                elif kind == "error":
                    yield Event("error", text=_error_text(msg))
        finally:
            self._closed.set()

    async def close(self) -> None:
        """Ask for the end and wait for it, so that the usage is final; then drop the connection."""
        try:
            await self.send("session.close")
            if self._reading:  # whoever reads events() sees session.closed
                await asyncio.wait_for(self._closed.wait(), CLOSE_S)
        except Exception as exc:
            log.debug("live session closed uncleanly: %s", exc)
        finally:
            await self._ws.close()


PROVIDERS: dict[str, Callable[[Config], Provider]] = {"openai": OpenAIProvider}


def split_result(text: str) -> list[str]:
    """``text`` in pieces one append takes, cut at a paragraph, sentence or word."""
    text, parts = text.strip(), []
    while text and len(parts) < MAX_RESULT_PARTS:
        if len(text) <= MAX_RESULT_CHARS:
            parts.append(text)
            break
        window = text[:MAX_RESULT_CHARS]
        cut = max(window.rfind("\n\n"), window.rfind(". ") + 1, window.rfind("\n"))
        if cut < MAX_RESULT_CHARS // 3:
            cut = window.rfind(" ")
        if cut <= 0:
            cut = MAX_RESULT_CHARS
        parts.append(text[:cut].strip())
        text = text[cut:].strip()
    return parts


# --- one device's conversation ----------------------------------------------------------------------


class Host(Protocol):
    """What a conversation needs from the adapter."""

    async def live_ask(self, session, words: str, context: list[tuple[str, str]]) -> Optional[str]:
        """Run the user's words as a Hermes turn for the device and return its answer; None: it was
        cancelled or replaced, and there is nothing to say. ``context``: exchanges Hermes has not seen."""

    async def live_fallback(self, session, recording: "Recording") -> None:
        """Answer a recording the ordinary way: the live service failed before it said anything."""

    async def live_speak(self, session, text: str) -> None:
        """Say ``text`` with Hermes's own text-to-speech: the live voice is gone."""


@dataclass
class Recording:
    id: str
    wav: bytes
    seconds: float


@dataclass
class _Turn:
    id: str
    recording: Optional[Recording]  # None: the model spoke by itself
    waiting_since: float            # for the model to speak; 0 once it does
    voice_at: float = 0.0           # the last audible output
    said: str = ""
    result: str = ""                # what Hermes answered
    spoke: bool = False             # audible audio went to the device
    asked: bool = False


class Conversation:
    """One device's live conversation, for as long as the device is connected; the session with the
    service opens and closes with use. All methods run on the hub's loop."""

    def __init__(self, session, config: Config, host: Host, provider: Optional[Provider] = None):
        self.session, self.config, self._host = session, config, host
        self._provider = provider or PROVIDERS[config.provider](config)
        self.rate = 24000 if session.speaker_rate >= 24000 else 16000
        self.history: deque[tuple[str, str]] = deque(maxlen=HISTORY)
        self._link: Optional[Link] = None
        self._link_tasks: list[asyncio.Task] = []  # end with the link
        self._opening: Optional[asyncio.Task] = None
        self._tasks: set[asyncio.Task] = set()
        self._asks: set[asyncio.Task] = set()
        self._closed = False
        self.error = ""               # why the last connection attempt failed; "" once one succeeds
        self.told = ""                # the error the user was last told about
        self._retry_at = 0.0
        # microphone
        self.recording = False
        self._take = 0                # counts recordings
        self._loud = False            # the user was heard in this recording
        self._resampler: Optional[audio.Resampler] = None
        self._mic = bytearray()       # waiting to be sent, at self.rate
        self._active_at = time.monotonic()
        # the user's words
        self._heard = ""              # since the last request to Hermes
        self._heard_line = ""         # of this turn, for the screen
        self._heard_at = 0.0
        self._context: list[tuple[str, str]] = []  # exchanges Hermes has not seen
        # output
        self._turn: Optional[_Turn] = None
        self._muted = False           # cancelled: nothing plays until the user speaks again
        self._held: list[Event] = []  # what the model said while the user was recording
        self._pause = bytearray()     # quiet output, played only if speech follows
        self._chunks: asyncio.Queue[bytes] = asyncio.Queue()
        self._placing = False         # the player holds a chunk and waits for the speaker
        self._out = None

    # -- state ------------------------------------------------------------------------

    @property
    def busy(self) -> bool:
        """In a turn: another voice must not start on the device now."""
        return self.recording or self._turn is not None

    @property
    def connected(self) -> bool:
        return self._link is not None

    @property
    def turn_id(self) -> Optional[str]:
        return self._turn.id if self._turn else None

    def _spawn(self, coro: Awaitable) -> asyncio.Task:
        task = asyncio.ensure_future(coro)
        self._tasks.add(task)
        task.add_done_callback(self._ended)
        return task

    def _ended(self, task: asyncio.Task) -> None:
        self._tasks.discard(task)
        if not task.cancelled() and (exc := task.exception()) is not None:
            log.warning("live voice for %s: %s: %s", self.session.device_id, type(exc).__name__, exc)

    # -- the recording ----------------------------------------------------------------

    def begin(self, rate: int) -> None:
        """The user started to record. The connection opens while they speak."""
        if self._closed:
            return
        turn, self._turn = self._turn, None  # talked over: the hub has stopped its audio
        if turn is not None:
            self._remember(turn)
        self._drop_output()
        self._take += 1
        self.recording, self._loud, self._muted = True, False, False
        self._active_at = time.monotonic()
        self._heard_line = ""
        self._resampler = audio.Resampler(rate, self.rate)
        if self._link is None and (self._opening is None or self._opening.done()) \
                and time.monotonic() >= self._retry_at:
            self._opening = self._spawn(self._open())

    def feed(self, pcm: bytes) -> None:
        if not self.recording or self._resampler is None:
            return
        self._active_at = time.monotonic()
        if (self._held or not self._loud) and audio.rms(pcm) > MIC_RMS:
            self._loud = True
            self._held.clear()  # the user went on speaking: that reply was to half of it
        self._mic += self._resampler.process(pcm)
        if (over := len(self._mic) - MIC_BUFFER_S * self.rate * 2) > 0:
            del self._mic[:over]

    def drop(self) -> None:
        """The recording was cancelled, or was too short to be one."""
        if not self.recording:
            return
        self.recording = False
        self._mic.clear()
        self._heard = self._heard_line = ""
        self._drop_output()
        self._muted = True
        if self._link is not None and self._loud:
            self._spawn(self._hush())

    async def finish(self, recording: Recording, turn: str) -> bool:
        """The user is done speaking. True: the answer comes from here. False: it can't, so answer the
        ordinary way."""
        if self._closed or not self.recording:
            return False
        take = self._take
        if self._link is None and self._opening is not None and not self._opening.done():
            await asyncio.wait({self._opening}, timeout=CONNECT_S)
            if take != self._take:
                return self._link is not None  # they speak again, and the model hears both
        self.recording = False
        if self._closed or self._link is None:
            self._mic.clear()
            self._held.clear()
            return False
        self._active_at = time.monotonic()
        self._turn = _Turn(turn, recording, waiting_since=time.monotonic())
        await self.session.turn_start(turn)
        await self._show_heard()
        held, self._held = self._held, []
        for event in held:
            await self._on_output(event)
        return True

    # -- the user's other actions -----------------------------------------------------

    async def _hush(self) -> None:
        if self._link is not None:
            try:
                await self._link.hush()
            except Exception as exc:
                log.debug("live: %s", exc)

    async def cancel(self) -> bool:
        """Stop what is said and asked: CANCEL, or a typed message that Hermes answers. True when a
        live turn was stopped."""
        turn, self._turn = self._turn, None
        self._muted = True
        self._drop_output()
        for task in list(self._asks):
            task.cancel()
        if turn is not None:
            self._remember(turn)
            await self.session.turn_end(turn.id, "cancelled")
        self._heard = ""
        await self._hush()
        return turn is not None

    async def close(self, reason: str = "") -> None:
        """For good: the device left, or the conversation is no longer its user's."""
        if self._closed:
            return
        self._closed = True
        self.recording, self._muted = False, True
        turn, self._turn = self._turn, None
        self._drop_output()
        for task in list(self._asks):
            task.cancel()
        if self._opening is not None:
            self._opening.cancel()
        link = self._detach()
        if turn is not None and not self.session.closed:
            await self._quietly(self.session.turn_end(turn.id, "cancelled"))
        if link is not None:
            await self._retire(link, reason)

    # -- the connection ---------------------------------------------------------------

    async def _open(self) -> None:
        started = time.monotonic()
        try:
            link = await asyncio.wait_for(self._provider.open(
                rate=self.rate, instructions=INSTRUCTIONS.format(name=self.session.name.replace('"', "'")),
                history=list(self.history)), CONNECT_S)
        except (LiveError, asyncio.TimeoutError, OSError) as exc:
            self.error = str(exc) or "it took too long to connect"
            self._retry_at = time.monotonic() + RETRY_S
            log.warning("live voice for %s: cannot connect: %s", self.session.device_id, self.error)
            return
        self.error = self.told = ""
        self._link = link
        log.info("live voice for %s: connected in %.2f s", self.session.device_id, time.monotonic() - started)
        self._link_tasks = [self._spawn(job(link)) for job in (self._send_mic, self._player, self._watch)]
        self._spawn(self._receive(link))

    def _detach(self) -> Optional[Link]:
        """The link stops being the current one, with no await in between."""
        link, self._link = self._link, None
        tasks, self._link_tasks = self._link_tasks, []
        for task in tasks:
            if task is not asyncio.current_task():
                task.cancel()
        return link

    async def _retire(self, link: Link, reason: str) -> None:
        await self._quietly(link.close())
        seconds = getattr(link, "seconds", None)
        log.info("live voice for %s: closed%s%s", self.session.device_id, f" ({reason})" if reason else "",
                 f", {seconds:.0f} s used" if isinstance(seconds, (int, float)) else "")

    @staticmethod
    async def _quietly(coro: Awaitable) -> None:
        try:
            await coro
        except Exception as exc:
            log.debug("live: %s", exc)

    async def _lost(self, link: Link, why: str) -> None:
        """The session ended without us closing it."""
        if self._link is not link:
            return
        self._detach()
        self._spawn(self._retire(link, why))
        self._mic.clear()
        if self._asks:  # Hermes is still working: its answer is spoken by Hermes when it comes
            return
        await self._give_up()

    async def _give_up(self) -> None:
        """The model will not finish this turn. Nobody is left without an answer: what Hermes answered is
        spoken by Hermes, and a turn that got nothing yet goes the ordinary way."""
        turn, self._turn = self._turn, None
        if turn is None:
            return
        self._muted = True  # a late answer would speak over the other one
        self._drop_output()
        if turn.result:
            await self._deliver(turn)
        elif turn.recording is not None and not turn.spoke and not turn.asked:
            self._heard = self._heard_line = ""
            await self._host.live_fallback(self.session, turn.recording)
        else:
            self._remember(turn)
            await self.session.turn_end(turn.id, "failure")
            await self.session.send_notice("Live voice stopped. Try again.")

    async def _deliver(self, turn: _Turn) -> None:
        turn.said = turn.result
        self._remember(turn)
        await self.session.send_reply(textfmt.for_device(turn.result, self.session.charset), turn=turn.id)
        await self.session.turn_end(turn.id, "success")
        if turn.waiting_since:  # else the voice went while it was saying it, and the screen has the rest
            await self._host.live_speak(self.session, turn.result)

    async def _send_mic(self, link: Link) -> None:
        """A continuous stream at the pace of speech, as the service expects: the recording while there
        is one, silence otherwise. What was recorded before the connection opened goes at twice that."""
        size = self.rate * 2 * FRAME_MS // 1000
        silence = bytes(size)
        loop = asyncio.get_running_loop()
        due = loop.time()
        try:
            while self._link is link:
                if len(self._mic) >= size:
                    frame = bytes(self._mic[:size])
                    del self._mic[:size]
                elif self.recording:
                    frame = b""  # its next audio is on the way: no gap of silence inside a word
                elif self._mic:
                    frame = bytes(self._mic).ljust(size, b"\0")
                    self._mic.clear()
                else:
                    frame = silence
                if frame:
                    await link.send_audio(frame)
                due += FRAME_MS / 1000 / (2 if len(self._mic) > 3 * size else 1)
                now = loop.time()
                if due < now - 0.5:
                    due = now  # the loop was held up: don't send a burst
                await asyncio.sleep(max(0.0, due - now))
        except Exception as exc:
            await self._lost(link, f"sending failed: {exc or type(exc).__name__}")

    async def _receive(self, link: Link) -> None:
        why = "the service ended the session"
        try:
            async for event in link.events():
                if event.kind == "error":
                    log.warning("live voice for %s: %s", self.session.device_id, event.text)
                    why = event.text
                elif self._link is link:
                    await self._on_event(link, event)
        except Exception as exc:
            why = f"{type(exc).__name__}: {exc}"
        await self._lost(link, why)

    async def _on_event(self, link: Link, event: Event) -> None:
        if event.kind == "ask":
            task = self._spawn(self._ask(link, event.id))
            self._asks.add(task)
            task.add_done_callback(self._asks.discard)
        elif self._muted:
            return
        elif event.kind == "heard":
            self._heard += event.text
            self._heard_line += event.text
            self._heard_at = time.monotonic()
            if not self.recording:  # the device shows it once the recording is sent
                await self._show_heard()
        elif self.recording:
            self._held.append(event)
        else:
            await self._on_output(event)

    async def _on_output(self, event: Event) -> None:
        if event.kind == "audio":
            await self._play(event.pcm)
        elif event.text:
            turn = self._turn or await self._own_turn()
            turn.said += event.text
            await self.session.send_delta(textfmt.for_device(turn.said.strip(), self.session.charset), turn=turn.id)

    async def _show_heard(self) -> None:
        if text := self._heard_line.strip():
            await self.session.send_transcript(textfmt.for_device(text, self.session.charset))

    async def _own_turn(self) -> _Turn:
        """The model speaks outside a turn: more of a reply after a long pause, or a late result."""
        turn = self._turn = _Turn(f"{self.session.session_id}:voice-{uuid.uuid4().hex[:8]}", None,
                                  waiting_since=time.monotonic())
        await self.session.turn_start(turn.id)
        return turn

    # -- Hermes -----------------------------------------------------------------------

    async def _ask(self, link: Link, ask_id: str) -> None:
        # The request carries no text: it is what the user said, whose transcript may still be coming.
        since = time.monotonic()
        while True:
            now = time.monotonic()
            if self.recording:
                since = now
            elif now - since > SETTLE_MAX_S or (self._heard.strip() and now - self._heard_at > SETTLE_S):
                break
            await asyncio.sleep(0.05)
        if self._muted:
            await self._answer(link, ask_id, "The user cancelled this. Say nothing.", quiet=True)
            return
        words, self._heard = self._heard.strip(), ""
        if not words and self._context and any(role == "user" for role, _ in self._context):
            # It asks about a turn that already ended.
            last = max(i for i, (role, _) in enumerate(self._context) if role == "user")
            words = self._context.pop(last)[1]
        if not words:
            if len(self._asks) > 1 or (self._turn is not None and self._turn.asked):
                await self._answer(link, ask_id, "This is part of the request before it. Say nothing about it.",
                                   quiet=True)
            else:
                await self._answer(link, ask_id, "The words could not be made out. Ask the user to repeat them.")
            return
        turn = self._turn or await self._own_turn()
        turn.asked = True
        context, self._context = self._context, []
        try:
            result = await asyncio.wait_for(self._host.live_ask(self.session, words, context), ASK_TIMEOUT_S)
        except asyncio.TimeoutError:
            result = "That is taking too long, and did not finish."
        except Exception as exc:
            log.warning("live voice for %s: Hermes failed: %s", self.session.device_id, exc)
            result = "Something went wrong and the request did not finish."
        self._active_at = time.monotonic()
        others = len(self._asks) > 1  # a newer request, whose answer the turn waits for
        if result is None:
            if self._link is link:
                await self._answer(link, ask_id, "This was cancelled or replaced. Say nothing about it.", quiet=True)
            if not others and self._turn is not None and not self._turn.spoke:
                turn, self._turn = self._turn, None
                self._remember(turn)
                await self.session.turn_end(turn.id, "cancelled")
            return
        result = result.strip() or "It is done; there is nothing more to report."
        if self.recording:  # the user speaks over it: the model has the answer and decides
            await self._answer(link, ask_id, result)
            return
        turn = self._turn or await self._own_turn()
        turn.asked, turn.result, turn.waiting_since = True, result, time.monotonic()
        if self._link is link:
            await self._answer(link, ask_id, result)
        elif not others:
            self._asks.discard(asyncio.current_task())
            await self._give_up()

    async def _answer(self, link: Link, ask_id: str, text: str, quiet: bool = False) -> None:
        try:
            await link.answer(ask_id, textfmt.strip_markdown(text), quiet)
        except Exception as exc:  # the connection ended: _receive sees it and gives the turn up
            log.debug("live: %s", exc)

    # -- the reply --------------------------------------------------------------------

    def _drop_output(self) -> None:
        self._held.clear()
        self._pause.clear()
        while not self._chunks.empty():
            self._chunks.get_nowait()
        out, self._out = self._out, None
        if out is not None and not out.aborted and not self.session.closed and out.playing:
            self._spawn(self._quietly(out.abort()))

    async def _play(self, pcm: bytes) -> None:
        """Queue output. Quiet is kept back until speech follows it, so that the end of the speech is the
        end of the stream."""
        now = time.monotonic()
        turn = self._turn
        if audio.rms(pcm) <= OUTPUT_RMS:
            if turn is not None and turn.voice_at and now - turn.voice_at < REPLY_END_S:
                self._pause += pcm
            return
        if turn is None:
            turn = await self._own_turn()
        self._active_at = turn.voice_at = now
        turn.spoke, turn.waiting_since = True, 0.0
        if self._pause:
            pcm, self._pause = bytes(self._pause) + pcm, bytearray()
        self._chunks.put_nowait(pcm)

    async def _player(self, link: Link) -> None:
        while self._link is link:
            pcm = await self._chunks.get()
            take, self._placing = self._take, True
            try:
                if self._out is not None and self._out.closed:
                    await self._out.wait_played()  # a new stream drops what the device still has to play
                    self._out = None
                if self._muted or self.recording or take != self._take or self._turn is None:
                    continue
                if self._out is None:
                    self._out = await self.session.open_audio(self.rate, turn=self._turn.id)
                self._out.write(pcm)
            except Exception as exc:  # the device is gone, and its session closes this conversation
                log.debug("live audio not played: %s", exc)
            finally:
                self._placing = False

    async def _watch(self, link: Link) -> None:
        """Ends replies, gives up on a silent model, and closes a session nobody continues."""
        while self._link is link:
            await asyncio.sleep(0.1)
            if self.recording:
                continue
            now, turn = time.monotonic(), self._turn
            if turn is None:
                if not self._asks and now - self._active_at > self.config.idle_s:
                    self._detach()
                    self._spawn(self._retire(link, "idle"))
                continue
            if len(self._mic) > self.rate:  # still sending what was said
                if turn.waiting_since:
                    turn.waiting_since = now
                continue
            quiet = self._chunks.empty() and not self._placing and now - turn.voice_at > REPLY_END_S
            if quiet and self._out is not None and not self._out.closed:
                self._out.finish()
                self._pause.clear()
            if self._asks:
                continue
            if not turn.waiting_since:
                if quiet:
                    await self._end_turn(turn)
            elif now - turn.waiting_since > NO_REPLY_S:
                if turn.asked or turn.recording is None or self._heard_line.strip():
                    log.warning("live voice for %s: the model did not answer", self.session.device_id)
                    await self._give_up()
                else:  # nothing was said, so there is nothing to answer
                    self._turn = None
                    await self.session.turn_end(turn.id, "cancelled")

    async def _end_turn(self, turn: _Turn) -> None:
        self._turn = None
        self._remember(turn)
        # The screen keeps Hermes's own answer: it may hold a list or a code that the voice summed up.
        if text := (turn.result or turn.said).strip():
            await self.session.send_reply(textfmt.for_device(text, self.session.charset), turn=turn.id)
        await self.session.turn_end(turn.id, "success")

    def _remember(self, turn: _Turn) -> None:
        """Keep the exchange for the next session, and for Hermes unless Hermes answered it."""
        for role, text in (("user", self._heard_line), ("assistant", turn.said)):
            if text := " ".join(text.split())[:HISTORY_CHARS]:
                self.history.append((role, text))
                if not turn.asked:
                    self._context.append((role, text))
        del self._context[:-CONTEXT]
        self._heard_line = ""
        if not turn.asked:
            self._heard = ""  # it is context now, not part of the next request


def request_text(words: str, context: list[tuple[str, str]]) -> str:
    """The user's words as a message for Hermes, with what it has not seen of the conversation."""
    if not context:
        return words
    lines = "\n".join(f"{'User' if role == 'user' else 'Voice assistant'}: {text}" for role, text in context)
    return f"{words}\n\n[Said just before, by voice, for context:\n{lines}]"
