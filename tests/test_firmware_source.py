"""The firmware's source: patterns that broke the device and must not come back."""

from __future__ import annotations

import re

from conftest import REPO

FIRMWARE = REPO / "firmware"


def _code_lines(path):
    """Each line without its // comment, with its number."""
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        yield number, line.split("//", 1)[0]


def test_firmware_never_calls_the_websocket_close_that_ignores_its_timeout():
    # esp_websocket_client_close() sends its close frame with no time limit (esp_websocket_client
    # 1.8.0), whatever timeout it is given. With Wi-Fi gone that write never finishes, and the app task
    # that called it stopped drawing, reading touch and retrying Wi-Fi until a hard reset. Closing goes
    # through hg::ws::process() (drivers/ws_link.hpp), which limits every wait.
    call = re.compile(r"\besp_websocket_client_close(_with_[a-z_]+)?\s*\(")
    found = []
    for path in sorted(FIRMWARE.rglob("*")):
        if path.suffix not in (".c", ".cpp", ".h", ".hpp") or "managed_components" in path.parts \
                or ".pio" in path.parts:
            continue
        for number, code in _code_lines(path):
            if call.search(code):
                found.append(f"{path.relative_to(REPO)}:{number}: {code.strip()}")
    assert not found, "\n".join(found)


def test_the_websocket_transport_never_waits_without_a_limit_on_the_app_task():
    # The app task hands clients to the send task and queues messages for it. A wait with no limit
    # there wedges the device when the send task is stuck: the event queue fills and only a reset
    # clears it (#136). A stuck send task is caught by WsTransport::stuck() and restarts the device.
    path = FIRMWARE / "esp32" / "main" / "port_ws.cpp"
    found = []
    for number, code in _code_lines(path):
        if re.search(r"\bxQueueSend\w*\s*\(", code) and "portMAX_DELAY" in code:
            found.append(f"{path.relative_to(REPO)}:{number}: {code.strip()}")
    assert not found, "\n".join(found)


# wireguard-lwip's device state is shared by lwIP's thread (netif output) and TailTiny's WireGuard
# task (timers, incoming packets); TailTiny's UDP send waits for lwIP's thread. So in
# wireguardif.c the keys, counters, handshake state and peer table are only touched under
# WG_LOCK, and nothing that sends or enters lwIP runs under it (upstream since TailTiny 3.1.0;
# components/TAILTINY.md).
WG_STATE_CALLS = (
    "wireguard_encrypt_packet", "wireguard_decrypt_packet", "keypair_destroy", "keypair_update",
    "wireguard_start_session", "wireguard_create_handshake_initiation",
    "wireguard_create_handshake_response", "wireguard_process_handshake_response",
    "wireguard_process_initiation_message", "wireguard_process_cookie_message",
    "wireguardif_initiate_handshake", "wireguardif_lookup_peer", "peer_lookup_by_allowed_ip",
    "peer_lookup_by_receiver", "peer_lookup_by_handshake", "peer_lookup_by_pubkey", "peer_alloc",
    "wireguardif_seal_locked", "wireguardif_process_data_message_locked",
    "wireguardif_make_handshake_response_locked",
)
WG_UNLOCKED_CALLS = (
    "wireguardif_endpoint_output", "wireguardif_device_output", "wireguardif_send_sealed",
    "wireguardif_send_keepalive", "wireguardif_output_to_peer", "wireguard_start_handshake",
    "wg_netif_set_link", "tcpip_api_call", "udp_sendto", "derp_output_fn", "udp_output_fn",
    "netif->input",
)
# Helpers that only ever run with the lock already held (each is checked as a caller too).
WG_LOCKED_HELPERS = ("wireguardif_initiate_handshake", "wireguardif_lookup_peer")


def _wg_functions(path=None):
    """(name, lines) for each function in wireguardif.c. A function's brace may be on its
    definition line or the next; any other top-level brace that opens neither a type nor an
    initializer fails, so a layout change can't drop a function from the lock check."""
    path = path or FIRMWARE / "esp32" / "components" / "wireguard_lwip" / "src" / "wireguardif.c"
    name, pending, depth, body = None, None, 0, []
    for number, code in _code_lines(path):
        code = re.sub(r"/\*.*?\*/", "", code)
        if depth == 0:
            definition = re.match(r"^(?:static\s+)?[\w\s\*]+?\b(\w+)\s*\([^;]*$", code)
            if definition and "{" in code:
                name, body, pending = definition.group(1), [], None
            elif definition:
                pending = definition.group(1)
            elif pending and "{" in code:  # the brace after a signature that spans lines
                name, body, pending = pending, [], None
            elif "{" in code and not re.match(r"\s*#|\s*(?:static\s+|const\s+)*(?:struct|union|enum)\b|.*=\s*\{", code):
                raise AssertionError(f"{path.name}:{number}: a top-level brace the lock check can't place")
        if name:
            body.append((number, code))
        depth += code.count("{") - code.count("}")
        if name and depth == 0 and body:
            yield name, body
            name = None


def test_the_lock_check_reads_a_function_whose_brace_is_on_its_own_line(tmp_path):
    source = tmp_path / "wireguardif.c"
    source.write_text("static void wireguardif_process_response_message(struct wireguard_device *device)\n"
                      "{\n\twireguard_start_session(peer, true);\n}\n", encoding="utf-8")
    assert [name for name, _ in _wg_functions(source)] == ["wireguardif_process_response_message"]


def test_wireguard_state_is_used_only_under_its_lock_and_never_sends_under_it():
    state = re.compile(r"\b(" + "|".join(WG_STATE_CALLS) + r")\s*\(")
    unlocked = re.compile(r"(\b(" + "|".join(c for c in WG_UNLOCKED_CALLS if "->" not in c)
                          + r")\s*\(|->input\s*\()")
    problems, checked = [], set()
    for name, body in _wg_functions():
        held = name.endswith("_locked") or name in WG_LOCKED_HELPERS
        for number, code in body[1:]:
            if re.search(r"\bWG_LOCK\s*\(", code):
                if held:
                    problems.append(f"wireguardif.c:{number}: {name} locks while holding the lock")
                held = True
            if state.search(code) and not held:
                problems.append(f"wireguardif.c:{number}: {name} calls {state.search(code).group(1)} without the lock")
            if unlocked.search(code) and held:
                problems.append(f"wireguardif.c:{number}: {name} sends or enters lwIP under the lock")
            if re.search(r"\bWG_UNLOCK\s*\(", code):
                held = False
            checked.add(name)
    assert {"wireguardif_output", "wireguardif_network_rx", "wireguardif_run_timers",
            "wireguard_start_handshake", "wireguardif_connect_derp"} <= checked
    assert not problems, "\n".join(problems)


def test_wireguard_device_is_not_kept_in_netif_state():
    # ESP-IDF's lwIP status callback takes netif->state for an esp_netif_t* and dereferences it
    # (components/TAILTINY.md). Only wireguardif_init() may use it, for its init data, and
    # ml_wg_mgr.c to pass that data in.
    components = FIRMWARE / "esp32" / "components"
    use = re.compile(r"\b\w*netif->state\b")
    found = []
    for folder in ("tailtiny", "wireguard_lwip"):
        for path in sorted((components / folder / "src").glob("*.c")):
            allowed = set()
            if path.name == "wireguardif.c":
                allowed = {n for name, body in _wg_functions(path) if name == "wireguardif_init" for n, _ in body}
            for number, code in _code_lines(path):
                if use.search(code) and number not in allowed and "netif->state = &wg_init;" not in code:
                    found.append(f"{path.name}:{number}: {code.strip()}")
            if path.name == "wireguardif.c":
                stored = [code.strip() for number, code in _code_lines(path)
                          if number in allowed and re.search(r"netif->state\s*=[^=]", code)
                          and "init_data" not in code]
                assert stored == ["netif->state = NULL;"], stored
    assert not found, "\n".join(found)


def test_tailtiny_is_reset_only_at_boot_before_it_starts():
    # tailtiny_factory_reset() must run before tailtiny_init() (tailtiny.h): on a running
    # node it frees the peer cache TailTiny's tasks still use, and the node can write its
    # keys back. factory-reset only leaves a flag (TailnetLink::forget()); TailnetLink::begin()
    # erases at the next boot, before Wi-Fi starts the node.
    call = re.compile(r"\btailtiny_factory_reset\s*\(")
    found = []
    for path in sorted((FIRMWARE / "esp32" / "main").glob("*.cpp")):
        function = None
        for number, code in _code_lines(path):
            if code.startswith("}"):
                function = None  # a definition at the top level ends here
            definition = re.match(r"^(?![#/}])\S.*?\b(\w+(?:::\w+)?)\s*\(", code)
            if definition and not code.rstrip().endswith(";"):
                function = definition.group(1)
            if call.search(code):
                found.append((path.name, function))
    assert found == [("port_tailnet.cpp", "TailnetLink::begin")], found


def test_tailnet_relay_certificate_is_verified():
    # TailTiny 3.1.0 verifies the DERP relay's certificate against ESP-IDF's CA bundle and the
    # relay's host name when CONFIG_ML_DERP_VERIFY_CERT is on (components/TAILTINY.md). It
    # defaults on but depends on MBEDTLS_CERTIFICATE_BUNDLE, so a board config dropping the
    # bundle, or a vendor update losing the check, would quietly connect to any relay.
    esp32 = FIRMWARE / "esp32"
    tailtiny = esp32 / "components" / "tailtiny"
    derp = (tailtiny / "src" / "ml_derp.c").read_text(encoding="utf-8")
    verify = [m.group(1) for m in re.finditer(r"#if CONFIG_ML_DERP_VERIFY_CERT\n(.*?)#(?:else|endif)", derp, re.S)
              if "mbedtls_ssl_conf_authmode" in m.group(1)]
    assert len(verify) == 1, "ml_derp.c should set the auth mode in one CONFIG_ML_DERP_VERIFY_CERT branch"
    assert "MBEDTLS_SSL_VERIFY_REQUIRED" in verify[0]
    assert "esp_crt_bundle_attach(" in verify[0]
    # The call itself, not the comment that names it.
    assert re.search(r"=\s*mbedtls_ssl_set_hostname\(&ml->derp\.ssl,\s*derp_host\)", derp)
    kconfig = (tailtiny / "Kconfig").read_text(encoding="utf-8")
    option = re.search(r"config ML_DERP_VERIFY_CERT\n(.*?)\n\s*help", kconfig, re.S)
    assert option and "default y" in option.group(1)
    assert "CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y" in (esp32 / "sdkconfig.defaults").read_text()
    off = re.compile(r"^(CONFIG_ML_DERP_VERIFY_CERT=n|# CONFIG_ML_DERP_VERIFY_CERT is not set"
                     r"|CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=n|# CONFIG_MBEDTLS_CERTIFICATE_BUNDLE is not set)",
                     re.M)
    found = [str(p.relative_to(REPO)) for p in sorted(esp32.rglob("sdkconfig.defaults*"))
             if ".pio" not in p.parts and off.search(p.read_text())]
    assert not found, found


def test_tailnet_relay_handshake_runs_off_the_ui_core():
    # The DERP relay's TLS handshake takes about 3 s of CPU at priority 5. On core 0 it starves
    # app_main's UI loop (core 0, priority 1) and the screen freezes while the tailnet connects.
    # TailTiny 3.2.0's CONFIG_ML_TASK_DERP_CORE moves the task; the tailnet build settings in
    # docs/hardware-validation.md#tailnet set it to 1, and no board may pin it back to 0.
    esp32 = FIRMWARE / "esp32"
    internal = (esp32 / "components" / "tailtiny" / "include" / "tailtiny_internal.h").read_text(encoding="utf-8")
    assert re.search(r"#define ML_TASK_DERP_CORE\s+CONFIG_ML_TASK_DERP_CORE\b", internal)
    assert re.search(r"#define ML_TASK_DERP_TX_CORE\s+ML_TASK_DERP_CORE\b", internal)
    docs = (REPO / "docs" / "hardware-validation.md").read_text(encoding="utf-8")
    section = docs[docs.index("## Tailnet"):]
    snippet = re.search(r"```text\n(.*?)```", section, re.S)
    assert snippet and re.search(r"^\s*CONFIG_ML_TASK_DERP_CORE=1$", snippet.group(1), re.M), \
        "the tailnet build settings should move the DERP task to core 1"
    pinned = re.compile(r"^CONFIG_ML_TASK_DERP_CORE=0$", re.M)
    found = [str(p.relative_to(REPO)) for p in sorted(esp32.rglob("sdkconfig.defaults*"))
             if ".pio" not in p.parts and pinned.search(p.read_text())]
    assert not found, found


def test_every_console_command_the_core_answers_is_registered_on_the_esp32():
    # ESP-IDF's console runs only the names registered in port_console.cpp's kCommands: a command the
    # core answers but that list lacks works in the simulator and is "Unrecognized command" on a
    # board. `face` shipped that way, with the docs saying it worked.
    core = set()
    for path in sorted((FIRMWARE / "core" / "src").glob("app*.cpp")):
        if path.name == "app.cpp":
            for _, code in _code_lines(path):
                core.update(re.findall(r'\bcmd == "([a-z-]+)"', code))
    assert {"help", "status", "perf", "face"} <= core  # the pattern still finds App::console's commands

    port = (FIRMWARE / "esp32" / "main" / "port_console.cpp").read_text(encoding="utf-8")
    listed = re.search(r"kCommands\[\]\s*=\s*\{(.*?)\};", port, re.S)
    assert listed, "port_console.cpp no longer lists its commands in kCommands"
    registered = set(re.findall(r'"([a-z-]+)"', listed.group(1)))

    # `yes` and `no` answer a question on the screen; they were never registered. Take a name off
    # this list when it is registered, and add none.
    unregistered = {"yes", "no"}
    assert unregistered.isdisjoint(registered), "registered now: take them off the list above"
    assert core - registered == unregistered
    assert registered <= core, f"registered but not answered by the core: {sorted(registered - core)}"


def test_sticks3_tap_pause_is_scoped_to_the_stick():
    boards = (FIRMWARE / "esp32/main/board.cpp").read_text(encoding="utf-8")
    stick = boards.split("#elif CONFIG_HG_BOARD_STICKS3\n")[-1].split("#elif", 1)[0]
    assert "b.codec.vad_end_silence_ms = 2000;" in stick
    assert boards.count("b.codec.vad_end_silence_ms = 2000;") == 1
