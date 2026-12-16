"""The local gateway tests need the whole conversation, even with long context notes."""

import json
from urllib.request import Request, urlopen

from fakes import fake_openai


def test_gateway_assertions_see_the_entire_turn_and_history(monkeypatch, tmp_path):
    requests = []
    log = tmp_path / "requests.jsonl"
    monkeypatch.setattr(fake_openai.Handler, "requests_log", requests)
    monkeypatch.setattr(fake_openai.Handler, "log_file", str(log))
    user = "hello again\n\n[Voice: " + "context " * 600 + "]"
    messages = [
        {"role": "system", "content": "test instructions"},
        {"role": "user", "content": "remember the word pineapple"},
        {"role": "assistant", "content": "OK"},
        {"role": "user", "content": user},
    ]
    server, port = fake_openai.start()
    try:
        data = json.dumps({"messages": messages}).encode()
        with urlopen(Request(f"http://127.0.0.1:{port}/v1/chat/completions", data=data), timeout=5) as response:
            assert "You said: hello again" in json.load(response)["choices"][0]["message"]["content"]
    finally:
        server.shutdown()
        server.server_close()

    request, = requests
    assert request["user"] == user
    assert request["history"] == "remember the word pineapple | OK | " + user
    # The optional standalone JSONL log still writes only its original bounded excerpts.
    saved = json.loads(log.read_text(encoding="utf-8"))
    assert saved["user"] == user[-200:]
    assert saved["history"] == request["history"][-4000:]
