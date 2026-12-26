"""A gadget behind Cloudflare Access: the device core in the simulator, the production hub, and
between them a TLS proxy that lets a WebSocket through only with the right service token.

The proxy stands in for Cloudflare: it answers as Access does, but it isn't Access.
"""

from __future__ import annotations

import logging
import shutil
import socket
import ssl
import subprocess
import threading

import pytest

from conftest import requires_sim

pytestmark = [requires_sim, pytest.mark.skipif(shutil.which("openssl") is None, reason="openssl makes the test certificate")]

CLIENT_ID = "0123456789abcdef0123456789abcdef.access"
SECRET = "cfast_" + "M" * 40 + "k3R8xQ2z"
WRONG = "cfast_" + "W" * 40 + "k3R8xQ2z"
LOGIN = "https://team.cloudflareaccess.com/cdn-cgi/access/login/gadget.example.com?meta=" + "x" * 1900


class AccessProxy:
    def __init__(self, folder, target_port: int, refusal: str = "302") -> None:
        self.refusal, self.target_port, self.secret = refusal, target_port, SECRET
        self.requests: list[str] = []
        cert, key = folder / "cert.pem", folder / "key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=localhost",
                        "-addext", "subjectAltName=DNS:localhost", "-keyout", str(key), "-out", str(cert)],
                       check=True, capture_output=True)
        self.cert = cert
        self._tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self._tls.load_cert_chain(cert, key)
        self._socket = socket.create_server(("127.0.0.1", 0))
        self.url = f"wss://localhost:{self._socket.getsockname()[1]}/gadget"
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self) -> None:
        while True:
            try:
                conn, _ = self._socket.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    def _serve(self, raw: socket.socket) -> None:
        try:
            with self._tls.wrap_socket(raw, server_side=True) as conn:
                request = b""
                while b"\r\n\r\n" not in request:
                    chunk = conn.recv(4096)
                    if not chunk:
                        return
                    request += chunk
                text = request.decode()
                self.requests.append(text)
                if f"CF-Access-Client-Id: {CLIENT_ID}\r\n" in text and f"CF-Access-Client-Secret: {self.secret}\r\n" in text:
                    self._relay(conn, request)
                elif self.refusal == "302":
                    conn.sendall(f"HTTP/1.1 302 Found\r\nLocation: {LOGIN}\r\nContent-Length: 0\r\n\r\n".encode())
                else:
                    conn.sendall(f"HTTP/1.1 {self.refusal} Refused\r\nContent-Length: 0\r\n\r\n".encode())
        except OSError:
            pass

    def _relay(self, conn: ssl.SSLSocket, request: bytes) -> None:
        with socket.create_connection(("127.0.0.1", self.target_port)) as upstream:
            upstream.sendall(request)

            def back() -> None:
                try:
                    while data := upstream.recv(65536):
                        conn.sendall(data)
                    conn.shutdown(socket.SHUT_RDWR)  # wakes the read below; close() alone would not
                except OSError:
                    pass

            threading.Thread(target=back, daemon=True).start()
            while data := conn.recv(65536):
                upstream.sendall(data)

    def close(self) -> None:
        self._socket.close()


@pytest.fixture
def home(devserver, make_sim, tmp_path, monkeypatch):
    """A gadget that is online at its home address, and a proxy in front of the same Hermes."""
    proxies = []

    def make(refusal: str = "302"):
        hub, _brain, url = devserver()
        proxy = AccessProxy(tmp_path, hub.bound_port, refusal)
        proxies.append(proxy)
        monkeypatch.setenv("SSL_CERT_FILE", str(proxy.cert))
        sim = make_sim(url)
        assert sim.wait_screen("ready", timeout=10)
        return hub, proxy, sim, url

    yield make
    for proxy in proxies:
        proxy.close()


def _test(sim, url: str, secret: str) -> dict:
    assert sim.console(f"server {url} {CLIENT_ID} {secret}") == "@ok server test"
    assert sim.wait_for(lambda: sim.status()["server_test"]["state"] != "testing", timeout=20)
    return sim.status()["server_test"]


@pytest.mark.parametrize("refusal", ["302", "401", "403"])
def test_a_refused_token_returns_home_still_paired(home, refusal):
    _hub, proxy, sim, url = home(refusal)
    device_id = sim.status()["device_id"]
    result = _test(sim, proxy.url, WRONG)
    assert result["state"] == "failed" and refusal in result["reason"]
    assert sim.wait_screen("ready", timeout=10)
    status = sim.status()
    assert (status["server"], status["cf_access"], status["paired"], status["device_id"]) == (url, "off", True, device_id)
    assert len(proxy.requests) == 1


def test_an_accepted_token_moves_the_gadget_and_survives_a_restart(home, make_sim):
    hub, proxy, sim, url = home()
    assert _test(sim, proxy.url, SECRET)["state"] == "saved"
    assert sim.wait_screen("ready", timeout=10)
    sim.type_text("ping")
    assert sim.wait_for(lambda: (sim.last_received("reply") or {}).get("text") == "You said: ping", timeout=10)
    status = sim.status()
    assert (status["server"], status["cf_access"], status["paired"]) == (proxy.url, "on", True)
    assert len(hub.store.devices()) == 1  # the same gadget, not a new one
    sim.close()

    again = make_sim("")  # no address on the command line: what the gadget saved
    assert again.wait_screen("ready", timeout=10)
    assert again.status()["server"] == proxy.url

    proxy.secret = WRONG  # the token was replaced in Cloudflare
    assert _test(again, proxy.url, SECRET)["state"] == "failed"
    assert _test(again, proxy.url, WRONG)["state"] == "saved"
    assert _test_without_token(again, url)["state"] == "saved"  # and home again
    assert again.wait_screen("ready", timeout=10)


def _test_without_token(sim, url: str) -> dict:
    assert sim.console(f"server {url}") == "@ok server test"
    assert sim.wait_for(lambda: sim.status()["server_test"]["state"] != "testing", timeout=20)
    return sim.status()["server_test"]


def test_the_secret_is_in_no_log_status_or_report(home, caplog):
    caplog.set_level(logging.DEBUG)
    _hub, proxy, sim, _url = home()
    _test(sim, proxy.url, WRONG)
    _test(sim, proxy.url, SECRET)
    assert sim.wait_screen("ready", timeout=10)
    assert any(SECRET in request for request in proxy.requests)  # it was really sent
    # Not Hermes's side: at debug level its WebSocket server prints every header the proxy passes on.
    gadget_log = "\n".join(r.getMessage() for r in caplog.records if r.name != "websockets.server")
    seen = gadget_log + repr(sim.logs) + repr(sim.sent) + repr(sim.received)
    seen += "".join(sim.console(line) for line in ("status", "diag", "help", "get cf_access"))
    assert "MMMM" not in seen and "WWWW" not in seen and CLIENT_ID not in seen
