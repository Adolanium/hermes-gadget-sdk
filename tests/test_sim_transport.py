"""The simulator's and the Linux client's WebSocket transport, against a real server."""

from __future__ import annotations

import socket
import threading

import pytest

from hermes_gadget.sim.transport import WsTransport


class Server:
    """Answers every request with one fixed response and keeps what it was sent."""

    def __init__(self, response: str) -> None:
        self.response = response.encode()
        self.requests: list[str] = []
        self._socket = socket.create_server(("127.0.0.1", 0))
        self.port = self._socket.getsockname()[1]
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self) -> None:
        while True:
            try:
                conn, _ = self._socket.accept()
            except OSError:
                return
            with conn:
                conn.settimeout(5)
                request = b""
                while b"\r\n\r\n" not in request:
                    chunk = conn.recv(4096)
                    if not chunk:
                        break
                    request += chunk
                self.requests.append(request.decode())
                conn.sendall(self.response)

    def close(self) -> None:
        self._socket.close()


@pytest.fixture
def transport():
    t = WsTransport()
    yield t
    t.shutdown()


@pytest.mark.parametrize("status", ["301 Moved Permanently", "302 Found", "307 Temporary Redirect", "308 Permanent Redirect"])
def test_a_redirect_is_reported_and_not_followed(transport, status):
    target = Server("HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n")
    server = Server(f"HTTP/1.1 {status}\r\nLocation: ws://127.0.0.1:{target.port}/login\r\nContent-Length: 0\r\n\r\n")
    try:
        transport.connect(f"ws://127.0.0.1:{server.port}/gadget", "hermes-gadget.v1")
        event = transport.events.get(timeout=10)
        assert event.kind == "closed"
        assert f"HTTP {status[:3]}" in event.data
        assert len(server.requests) == 1
        assert target.requests == []
    finally:
        server.close()
        target.close()
