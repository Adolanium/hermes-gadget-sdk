"""A stand-in for the live voice service: the WebSocket side of plugin/live.py's OpenAIProvider.

It speaks when a test's ``script`` tells it to: the script gets each session once it has started, and
awaits ``heard()`` (loud audio followed by silence) to know that the user spoke.
"""

from __future__ import annotations

import asyncio
import base64
import json
import math
import struct


def tone(ms: int, rate: int = 16000, amplitude: int = 8000) -> bytes:
    return b"".join(struct.pack("<h", int(amplitude * math.sin(i * 0.17))) for i in range(rate * ms // 1000))


class Session:
    def __init__(self, ws, start: dict, headers):
        self.ws, self.start, self.headers = ws, start, headers
        self.rate = start["audio"]["format"]["rate"]
        self.messages: list[dict] = []  # everything but audio
        self.audio = bytearray()
        self._loud = self._quiet = 0
        self._utterances: asyncio.Queue = asyncio.Queue()
        self._results: asyncio.Queue = asyncio.Queue()

    async def send(self, type_: str, **fields) -> None:
        await self.ws.send(json.dumps({"type": type_, **fields}))

    async def heard(self) -> None:
        """The user said something and stopped."""
        await self._utterances.get()

    async def transcript(self, text: str) -> None:
        for word in text.split(" "):
            await self.send("session.input_transcript.delta", delta=word + " ")

    async def say(self, text: str, ms: int = 200) -> None:
        await self.send("session.output_transcript.delta", delta=text + " ")
        await self.send("session.output_audio.delta", delta=base64.b64encode(tone(ms, self.rate)).decode())

    async def ask(self, id_: str = "d1") -> None:
        await self.send("session.delegation.created", offset_ms=0, delegation={"id": id_, "target": "client"})

    async def result(self) -> dict:
        return await self._results.get()

    def _on(self, msg: dict) -> None:
        if msg["type"] != "session.input_audio.append":
            self.messages.append(msg)
            if msg["type"] == "session.commentary.append":
                self._results.put_nowait(msg)
            return
        pcm = base64.b64decode(msg["audio"])
        self.audio += pcm
        peak = max((abs(v) for (v,) in struct.iter_unpack("<h", pcm)), default=0)
        if peak > 200:
            self._loud, self._quiet = self._loud + 1, 0
        elif self._loud:
            self._quiet += 1
            if self._quiet >= 5:
                self._loud = self._quiet = 0
                self._utterances.put_nowait(True)


class FakeLive:
    def __init__(self, script, key: str = "test-key"):
        self.script, self.key = script, key
        self.sessions: list[Session] = []
        self.refused = 0
        self.failed: list[BaseException] = []

    async def start(self) -> str:
        from websockets.asyncio.server import serve

        self._server = await serve(self._serve, "127.0.0.1", 0, process_request=self._check)
        return f"ws://127.0.0.1:{self._server.sockets[0].getsockname()[1]}/v1/live/sessions"

    async def stop(self) -> None:
        self._server.close()
        await self._server.wait_closed()

    def _check(self, connection, request):
        if request.headers.get("Authorization") != f"Bearer {self.key}":
            self.refused += 1
            return connection.respond(401, "bad key\n")

    async def _serve(self, ws) -> None:
        first = json.loads(await ws.recv())
        assert first["type"] == "session.start", first
        session = Session(ws, first["session"], ws.request.headers)
        self.sessions.append(session)
        await session.send("session.started", session={})
        script = asyncio.ensure_future(self._run(session))
        try:
            async for raw in ws:
                msg = json.loads(raw)
                session._on(msg)
                if msg["type"] == "session.close":
                    await session.send("session.closed", reason="client_requested", usage={"seconds": 3})
                    return
        finally:
            script.cancel()

    async def _run(self, session: Session) -> None:
        try:
            await self.script(session)
        except Exception as exc:
            self.failed.append(exc)
