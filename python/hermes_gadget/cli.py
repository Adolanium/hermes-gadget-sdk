"""``hermes-gadget`` command line."""

from __future__ import annotations

import argparse
import asyncio
import json
import logging
import shutil
import subprocess
import sys
import time
from pathlib import Path

from . import __version__, paths


# -- sim ------------------------------------------------------------------------------------

def _make_sim(args):
    from .sim import Simulator

    state = Path(args.state_dir) if args.state_dir else paths.default_state_dir() / "sim" / args.name.replace(" ", "-").lower()
    return Simulator(url=args.url or "", board=args.board, name=args.name, token=args.token or "",
                     state_dir=state, live_audio=args.live_audio)


def cmd_sim(args) -> int:
    from .sim.native import SimLibraryError

    if args.live_audio:
        from .sim.audio_io import sounddevice_available

        if not sounddevice_available():
            print('error: --live-audio needs the audio extra: python -m pip install -e ".[audio]"',
                  file=sys.stderr)
            return 2
    try:
        sim = _make_sim(args)
    except SimLibraryError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    if args.headless:
        return run_script(sim, Path(args.script) if args.script else None)
    from .sim.window import SimulatorWindow

    SimulatorWindow(sim, zoom=args.zoom).run()
    return 0


class ScriptError(RuntimeError):
    pass


def run_script(sim, script: Path | None) -> int:
    """Headless driver: one command per line (see docs/simulator.md)."""
    lines = script.read_text(encoding="utf-8").splitlines() if script else ["wait ready 20", "status"]
    sim.start(network=True)
    try:
        for number, raw in enumerate(lines, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            cmd, _, rest = line.partition(" ")
            try:
                _script_step(sim, cmd, rest.strip())
            except ScriptError as exc:
                print(f"{script or '<default>'}:{number}: {exc}", file=sys.stderr)
                return 1
        return 0
    finally:
        sim.close()


def _script_step(sim, cmd: str, rest: str) -> None:
    if cmd == "wait":
        parts = rest.split()
        if not parts:
            raise ScriptError("wait needs a screen name")
        timeout = float(parts[1]) if len(parts) > 1 else 15.0
        if not sim.wait_screen(*parts[0].split("|"), timeout=timeout):
            raise ScriptError(f"timed out waiting for screen {parts[0]} (now {sim.device.screen()})")
        print(f"screen {sim.device.screen()}")
    elif cmd == "text":
        sim.type_text(rest)
    elif cmd in ("press", "release", "tap"):
        getattr(sim, cmd)(rest)
    elif cmd == "wav":
        print(f"speaking {rest} ({sim.speak_wav(rest):.1f}s)")
    elif cmd == "sleep":
        sim.run_for(float(rest))
    elif cmd == "console":
        print(sim.console(rest))
    elif cmd == "wifi":
        try:
            sim.set_wifi(json.loads(rest))
        except ValueError as exc:
            sys.exit(f"script: invalid Wi-Fi state: {exc}")
    elif cmd == "power":
        try:
            sim.set_power(json.loads(rest))
        except (ValueError, TypeError) as exc:
            raise ScriptError(f"invalid power reading: {exc}") from exc
    elif cmd == "facedown":
        if rest not in ("on", "off"):
            raise ScriptError("facedown needs on or off")
        if not sim.board.motion:
            raise ScriptError(f"the {sim.board.name} board has no motion sensor")
        sim.set_face_down(rest == "on")
    elif cmd == "time":
        if rest == "now":
            sim.set_wall_time(None)  # follow the computer's clock again
        else:
            try:
                sim.set_wall_time(time.strptime(rest, "%Y-%m-%dT%H:%M"))
            except ValueError as exc:
                raise ScriptError(f"invalid time {rest!r}: use YYYY-MM-DDTHH:MM or 'now'") from exc
    elif cmd == "status":
        print(sim.status())
    elif cmd == "screenshot":
        print(f"saved {sim.screenshot(rest)}")
    elif cmd == "expect":
        model = sim.last_received("reply") or {}
        if rest.lower() not in str(model.get("text", "")).lower():
            raise ScriptError(f"expected reply containing {rest!r}, last reply was {model.get('text')!r}")
        print(f"ok: reply contains {rest!r}")
    else:
        raise ScriptError(f"unknown command {cmd!r}")


# -- devserver ---------------------------------------------------------------------------------

def cmd_devserver(args) -> int:
    from . import devserver

    state = Path(args.state_dir) if args.state_dir else paths.default_state_dir() / "devserver"
    try:
        asyncio.run(devserver.serve(args.host, args.port, args.path, state, require_pairing=args.pairing,
                                    loopback=not args.no_loopback, token=args.token, language=args.language))
    except KeyboardInterrupt:
        pass
    return 0


# -- build-sim -----------------------------------------------------------------------------------

def cmd_build_sim(args) -> int:
    cmake = shutil.which("cmake")
    if not cmake:
        print("error: cmake not found on PATH", file=sys.stderr)
        return 2
    src, build = paths.firmware_dir(), paths.host_build_dir()
    configure = [cmake, "-S", str(src), "-B", str(build)]
    if args.generator:
        configure += ["-G", args.generator]
    if sys.platform != "win32":
        configure += [f"-DCMAKE_BUILD_TYPE={args.config}"]
    if args.cjk:
        configure += ["-DHG_CJK_FONT=ON"]
    for step in (configure, [cmake, "--build", str(build), "--config", args.config, "--parallel"]):
        print("+", " ".join(step))
        if subprocess.run(step).returncode != 0:
            return 1
    if args.test:
        ctest = shutil.which("ctest") or "ctest"
        if subprocess.run([ctest, "--test-dir", str(build), "-C", args.config, "--output-on-failure"]).returncode != 0:
            return 1
    lib = paths.find_sim_library()
    print(f"simulator library: {lib}")
    return 0 if lib else 1


# -- plugin install ---------------------------------------------------------------------------------

def cmd_plugin_install(args) -> int:
    home = Path(args.hermes_home) if args.hermes_home else paths.hermes_home()
    target = home / "plugins" / "gadget"
    source = paths.plugin_dir()
    if target.exists() or target.is_symlink():
        if not args.force:
            print(f"{target} exists; pass --force to replace it", file=sys.stderr)
            return 1
        if target.is_symlink() or target.is_file():
            target.unlink()
        else:
            shutil.rmtree(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    if args.link:
        try:
            target.symlink_to(source, target_is_directory=True)
        except OSError as exc:
            print(f"cannot create a symlink ({exc}); copying instead")
            args.link = False
    if not args.link:
        shutil.copytree(source, target, ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
    print(f"installed plugin -> {target}{' (linked)' if args.link else ''}")
    print("\nNext:")
    print("  hermes plugins enable gadget")
    print("  hermes config set platforms.gadget.enabled true")
    print("  hermes gateway run            # or restart your gateway service")
    print("  hermes gadget info            # shows the URL to give your device")
    return 0


# -- serial provisioning ----------------------------------------------------------------------------

def _serial(port: str, baud: int):
    try:
        import serial  # pyserial
    except ImportError:
        raise SystemExit("pyserial is required: pip install 'hermes-gadget[serial]'") from None
    return serial.Serial(port, baud, timeout=0.2)


def _serial_lines(ser, line: str, done, timeout: float) -> list[str]:
    """Send a console line and collect complete output lines until ``done(line)``.

    Long replies (``diag``) arrive over several reads, so a line counts only
    once its newline has arrived. Returns every line read, the last one being
    the line that satisfied ``done`` (or whatever arrived before the timeout).
    """
    ser.write((line + "\n").encode())
    end = time.monotonic() + timeout
    buf, lines = b"", []
    while time.monotonic() < end:
        buf += ser.read(512)
        *complete, buf = buf.split(b"\n")
        for raw in complete:
            text = raw.decode(errors="replace").rstrip("\r")
            lines.append(text)
            if done(text):
                return lines
    return lines


def _serial_command(ser, line: str, timeout: float = 3.0) -> str:
    """The first machine-readable ('@') reply to a console line, or ''."""
    lines = _serial_lines(ser, line, lambda text: text.startswith("@"), timeout)
    return lines[-1] if lines and lines[-1].startswith("@") else ""


def console_arg(value: str) -> str:
    """``value`` as one argument for the board's console. ESP-IDF splits a line at spaces and reads
    double quotes and backslashes, so quote it and escape those two."""
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def cmd_provision(args) -> int:
    settings = [("wifi_ssid", args.wifi_ssid), ("wifi_pass", args.wifi_pass), ("server", args.server),
                ("token", args.token), ("name", args.name)]
    for key, value in settings:
        if value is not None and not (value.isascii() and value.isprintable()):
            print(f"{key}: the board's console only takes printable ASCII; build this value into the firmware "
                  "with idf.py menuconfig instead", file=sys.stderr)
            return 2
    ser = _serial(args.port, args.baud)
    with ser:
        time.sleep(0.5)
        ser.reset_input_buffer()
        for key, value in settings:
            if value is None:
                continue
            reply = _serial_command(ser, f"set {key} {console_arg(value)}")
            shown = "<hidden>" if key in ("wifi_pass", "token") else value
            print(f"set {key} = {shown}: {reply or 'no answer'}")
            if not reply.startswith("@ok"):
                return 1
        print(_serial_command(ser, "status") or "no status reply")
    return 0


def wifi_line(command: str, ssid: str, *rest: str) -> str:
    """A `wifi` console line. The console drops anything but ASCII, so another name goes as hex."""
    if ssid.isascii() and ssid.isprintable():
        words = ["wifi", command, console_arg(ssid)]
    else:
        words = ["wifi", "hex", command, ssid.encode().hex()]
    return " ".join([*words, *rest])


def _wifi_password(ssid: str) -> str:
    """The password from a hidden prompt; typing and pasting both work."""
    import getpass

    # Without a terminal getpass falls back to an ordinary prompt that shows what is typed.
    if not sys.stdin.isatty():
        raise SystemExit("run this in a terminal: the password is asked for there and not shown")
    password = getpass.getpass(f"Password for {ssid}: ").strip("\r\n")
    if not password:
        raise SystemExit("no password given; use --open for a network without one")
    if not (password.isascii() and password.isprintable()):
        raise SystemExit("the password has a character that isn't printable ASCII; Wi-Fi passwords can't")
    return password


def _shown(text) -> str:
    """Text from the board, without what a terminal would act on."""
    return "".join(c if c.isprintable() else "?" for c in str(text))


def _wifi_state(network: dict) -> str:
    """Where a saved network is and why the last try to join it failed, as far as the board says."""
    states = {"connected": "connected", "in_range": "in range", "away": "away",
              "passed_over": "skipped for now", "joining": "joining"}
    said = [states.get(str(network.get("state")), "")]
    if "rssi" in network:
        said.append(f"{_shown(network['rssi'])} dBm")
    if network.get("error"):
        said.append(f"last join failed {_shown(network.get('error_s_ago', '?'))} s ago: {_shown(network['error'])}")
    return ", ".join(s for s in said if s)


def _wifi_jump_result(ser, ssid: str) -> int:
    """Waits for the join `wifi jump` started and says how it ended."""
    import json

    for _ in range(45):  # a try takes up to 20 s
        time.sleep(1)
        reply = _serial_command(ser, "wifi list")
        if not reply.startswith("@wifi "):
            continue
        network = next((n for n in json.loads(reply[len("@wifi "):])["networks"] if n["ssid"] == ssid), {})
        if network.get("state") == "connected":
            print(f"connected to {_shown(ssid)} ({_shown(network.get('rssi', '?'))} dBm)")
            return 0
        if network.get("error"):
            why = _shown(network["error"])
            print(f"{_shown(ssid)} wasn't seen: {why}" if why.startswith("reason 201 ") else
                  f"joining {_shown(ssid)} failed: {why}", file=sys.stderr)
            print("The gadget goes back to its networks in order.", file=sys.stderr)
            return 1
    print("no result yet; look again with: hermes-gadget wifi list", file=sys.stderr)
    return 1


def cmd_wifi(args) -> int:
    import json

    command = args.wifi_command
    ssid = getattr(args, "ssid", "")
    rest = []
    if command == "add":
        if "'" in ssid:
            print("Note: an iPhone's hotspot name has a curly apostrophe (\u2019), which is a different name. "
                  "Copy it from the phone if the gadget doesn't find this one.")
        if not args.open:
            rest = [console_arg(_wifi_password(ssid))]
    elif command == "move":
        rest = [str(args.position)]
    ser = _serial(args.port, args.baud)
    with ser:
        time.sleep(0.5)
        ser.reset_input_buffer()
        if command != "list":
            reply = _serial_command(ser, wifi_line(command, ssid, *rest))
            if not reply.startswith("@ok"):
                if reply.startswith("@error usage"):
                    reply = "this needs newer firmware on the gadget"
                print(f"{command} failed: {_shown(reply.removeprefix('@error ')) or 'no answer'}", file=sys.stderr)
                return 1
            if command == "jump":
                return _wifi_jump_result(ser, ssid)
        reply = _serial_command(ser, "wifi list")
    if not reply.startswith("@wifi "):
        print(f"no network list: {_shown(reply) or 'no answer'}", file=sys.stderr)
        return 1
    networks = json.loads(reply[len("@wifi "):])["networks"]
    for n, network in enumerate(networks, 1):
        state = _wifi_state(network)
        print(f"{n}. {_shown(network['ssid'])}" + (f"  ({state})" if state else ""))
    if not networks:
        print("no saved networks")
    return 0


def _wifi_summary(saved) -> list[str]:
    """The saved networks in a ``diag`` report, one line each."""
    networks = saved.get("networks") if isinstance(saved, dict) else None
    networks = [n for n in networks if isinstance(n, dict)] if isinstance(networks, list) else []
    if not networks:
        return []
    ago = saved.get("scan_s_ago")
    out = ["saved Wi-Fi networks, " + ("no scan yet:" if ago is None else f"last scan {_shown(ago)} s ago:")]
    for n, network in enumerate(networks, 1):
        state = _wifi_state(network) or "not known"
        if network.get("state") == "away":
            state = state.replace("away", "away: that scan didn't see this name", 1)
        if network.get("tested") is False and not network.get("error") and network.get("state") != "connected":
            state += ", not joined yet"
        out.append(f"  {n}. {_shown(network.get('ssid'))}  ({state})")
    return out


def _diag_summary(report: dict) -> list[str]:
    """A few lines from a ``diag`` report, for the terminal."""
    out = []
    if "firmware" in report:  # the app's part; a report from the port alone has no firmware line
        out.append(f"firmware {report.get('firmware')} on {report.get('board')} ({report.get('device_id')})")
    if "reset_reason" in report:
        out.append(f"reset reason: {report['reset_reason']}, up {report.get('uptime_s', '?')} s")
    parts = report.get("parts")
    if isinstance(parts, dict):
        out.append("parts: " + ", ".join(
            f"{k} {'yes' if v is True else 'no' if v is False else v}" for k, v in parts.items()))
    if isinstance(report.get("i2c"), list):
        out.append("I2C: " + (", ".join(report["i2c"]) or "nothing answered"))
    moment = report.get("time")
    if isinstance(moment, dict):
        out.append(f"time: {'valid' if moment.get('valid') else 'not valid'}, "
                   f"{'synced' if moment.get('synced') else 'not synced'}, "
                   f"{moment.get('utc') or 'no time kept yet'}")
    wifi = report.get("wifi")
    if isinstance(wifi, dict):
        out.append(f"Wi-Fi: joined {wifi.get('ssid')} ({wifi.get('rssi')} dBm), {wifi.get('ip', 'no address')}"
                   if wifi.get("joined") else "Wi-Fi: not joined")
    out += _wifi_summary(report.get("wifi_networks"))
    touch = report.get("touch")
    if isinstance(touch, dict) and "reads" in touch:
        out.append(f"touch: {touch.get('controller')} read on {touch.get('read_on')}, {touch.get('reads')} reads, "
                   f"{touch.get('read_errors')} failed ({touch.get('error_streak')} in a row), last good read "
                   f"{touch.get('last_read_ms_ago')} ms ago, task last ran {touch.get('task_ms_ago')} ms ago, "
                   f"{touch.get('events_dropped')} events dropped")
    events = report.get("events")
    if isinstance(events, dict) and events.get("dropped"):
        out.append(f"event queue: {events['dropped']} events dropped, peak {events.get('peak')} of {events.get('depth')}")
    crash = report.get("crash")
    if isinstance(crash, dict) and crash.get("state") == "saved":
        build = "this build" if crash.get("this_build") else f"build {crash.get('elf_sha256')}"
        out.append(f"last crash: task {crash.get('task')} at {crash.get('pc')} ({build}); "
                   "the full report lists its backtrace")
    if report.get("app") == "not answering":
        out.append("Hermes: the app task did not answer; this report comes from the port alone")
        return out
    app, conn = report.get("app") or {}, report.get("connection") or {}
    line = f"Hermes: {app.get('phase')}, {'paired' if app.get('paired') else 'not paired'}"
    if app.get("unpaired_reason"):
        line += f" ({app['unpaired_reason']})"
    if conn.get("last_close"):
        line += f", last connection ended: {conn['last_close']}"
    if app.get("error"):
        line += f", error: {app['error']}"
    out.append(line)
    return out


def cmd_diag(args) -> int:
    import json
    import re

    ser = _serial(args.port, args.baud)
    with ser:
        time.sleep(0.5)
        ser.reset_input_buffer()
        reply = _serial_command(ser, "diag", timeout=8.0)
        if not reply.startswith("@diag "):
            print(f"No diag report from {args.port} ({reply or 'no answer'}). Is the firmware running, "
                  "and is this its console port?", file=sys.stderr)
            return 1
        report = json.loads(reply[len("@diag "):])
        log = _serial_lines(ser, "diag log", lambda text: text == "@log end" or text.startswith("@error"), 8.0)
    log = [line for line in log if line != "@log end" and not line.startswith("gadget>")]

    stamp = time.strftime("%Y%m%d-%H%M%S")
    device = re.sub(r"[^A-Za-z0-9_.-]", "_", str(report.get("device_id") or "device"))
    path = Path(args.out) if args.out else Path(f"hermes-gadget-diag-{device}-{stamp}.txt")
    path.write_text(
        f"Hermes Gadget diagnostics from {args.port}, {time.strftime('%Y-%m-%d %H:%M:%S')}\n\n"
        f"== report ==\n{json.dumps(report, indent=2)}\n\n== recent log ==\n" + "\n".join(log) + "\n",
        encoding="utf-8")
    print("\n".join(_diag_summary(report)))
    print(f"\nSaved the full report to {path}. Attach it when you open an issue.")
    return 0


def cmd_console(args) -> int:
    ser = _serial(args.port, args.baud)
    print("Serial console - type commands (e.g. 'status', 'help'); Ctrl+C to exit.")
    import threading

    def reader():
        while ser.is_open:
            try:
                data = ser.read(256)
            except Exception:
                return
            if data:
                sys.stdout.write(data.decode(errors="replace"))
                sys.stdout.flush()

    threading.Thread(target=reader, daemon=True).start()
    try:
        for line in sys.stdin:
            ser.write(line.rstrip("\r\n").encode() + b"\n")
    except KeyboardInterrupt:
        pass
    finally:
        ser.close()
    return 0


# -- face -----------------------------------------------------------------------------------

def cmd_face(args) -> int:
    try:
        from . import face
    except ImportError as exc:  # Pillow lives behind the images extra
        print(f"the face command needs Pillow: pip install 'hermes-gadget[images]' ({exc})",
              file=sys.stderr)
        return 1
    if not face.MASTER.is_file():  # a face goes into the firmware, so it's made in a checkout
        print("hermes-gadget face runs from a checkout of the SDK (git clone "
              "https://github.com/Adolanium/hermes-gadget-sdk), where the firmware it builds into lives.",
              file=sys.stderr)
        return 1

    out = Path(args.out) if args.out else face.OUT_DEFAULT
    preview_path = Path(args.preview) if args.preview else None
    check_path = Path(args.check) if args.check else None
    image = Path(args.image).expanduser().resolve() if args.image else None

    opts = face.Options(
        mask=args.mask, threshold=args.threshold,
        crop=tuple(args.crop) if args.crop else None,
        plain=args.plain, blink=args.blink,
        face_x=args.face_x, eye_line=args.eye_line, eye_span=args.eye_span,
        eye_size=args.eye_size, eye_ratio=args.eye_ratio,
        eye_left=tuple(args.eye_left) if args.eye_left else None,
        eye_right=tuple(args.eye_right) if args.eye_right else None,
        eye_grow=args.eye_grow, mouth_grow=args.mouth_grow,
        mouth_x=args.mouth_x, mouth_y=args.mouth_y, mouth_w=args.mouth_w, mouth_h=args.mouth_h,
        ear_cup=tuple(args.ear_cup), think_dot=tuple(args.think_dot))

    # --pick places the features by hand, and writes nothing: it prints the flags
    # for a real run, so a mis-click cannot touch the shipped artwork.
    if args.pick:
        if image is None:
            print("--pick needs a picture: hermes-gadget face IMAGE --pick", file=sys.stderr)
            return 1
        face.pick_features(image, opts)
        return 0

    # Keep the shipped mascot profile unless its picture has custom feature options.
    if args.mascot or image is None or (image == face.MASTER and opts == face.Options()):
        face.write_mascot(out=out, preview_path=preview_path, check_path=check_path,
                          want_report=args.report)
        return 0

    face.write_face(image, opts, out=out, preview_path=preview_path, check_path=check_path,
                    want_report=args.report)
    return 0


# -- pack-update ----------------------------------------------------------------------------

def cmd_pack_update(args) -> int:
    from hermes_gadget_plugin.ota import UpdateError, pack_image

    try:
        payload = Path(args.payload).read_bytes()
    except OSError as exc:
        print(f"Can't read {args.payload}: {exc}", file=sys.stderr)
        return 1
    try:
        image = pack_image(payload, version=args.version, board=args.board)
    except UpdateError as exc:
        print(f"Can't pack {args.payload}: {exc.message}", file=sys.stderr)
        return 1
    try:
        Path(args.out).write_bytes(image)
    except OSError as exc:
        print(f"Can't write {args.out}: {exc}", file=sys.stderr)
        return 1
    print(f"{args.out}: {args.version} for {args.board}, {len(payload)} bytes of payload. "
          "Install it with: hermes gadget update <device> " + args.out)
    return 0


# -- entry point ----------------------------------------------------------------------------------------

def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="hermes-gadget", description="Hermes Gadget SDK tools")
    p.add_argument("--version", action="version", version=__version__)
    p.add_argument("-v", "--verbose", action="store_true")
    sub = p.add_subparsers(dest="command", required=True)

    from .linux.cli import add_parser
    add_parser(sub)

    from .sim.runner import BOARDS

    s = sub.add_parser("sim", help="Run the desktop simulator (the real device core)")
    s.add_argument("--url", help="Hermes gadget endpoint, e.g. ws://127.0.0.1:8765/gadget")
    s.add_argument("--board", default="sim-320x240", choices=sorted(BOARDS))
    s.add_argument("--name", default="Sim Gadget", help="Device name shown to Hermes")
    s.add_argument("--token", help="Access token, when the Hermes side requires one")
    s.add_argument("--state-dir", help="Where the simulated device keeps its NVS, audio and screenshots")
    s.add_argument("--live-audio", action="store_true", help="Use the PC microphone and speakers (needs sounddevice)")
    s.add_argument("--zoom", type=int, default=2)
    s.add_argument("--headless", action="store_true", help="No window; run --script (or connect and report)")
    s.add_argument("--script", help="Headless script file")
    s.set_defaults(func=cmd_sim)

    d = sub.add_parser("devserver", help="Run the device hub with a scripted brain (no Hermes needed)")
    d.add_argument("--host", default="0.0.0.0")
    d.add_argument("--port", type=int, default=8765)
    d.add_argument("--path", default="/gadget")
    d.add_argument("--pairing", action="store_true", help="Require pairing codes (approve from the console)")
    d.add_argument("--no-loopback", action="store_true", help="Do not play recorded voice back")
    d.add_argument("--token", help="Require this access token from devices")
    d.add_argument("--language", help="Name this language in welcome, as Hermes does (e.g. es); "
                   "devices whose language is auto follow it")
    d.add_argument("--state-dir")
    d.set_defaults(func=cmd_devserver)

    b = sub.add_parser("build-sim", help="Build the simulator library and core tests with CMake")
    b.add_argument("--config", default="Release")
    b.add_argument("--generator", help="CMake generator override")
    b.add_argument("--test", action="store_true", help="Also run the core unit tests")
    b.add_argument("--cjk", action="store_true", help="Taller text lines that fit the 12x12 CJK font (docs/cjk.md)")
    b.set_defaults(func=cmd_build_sim)

    pl = sub.add_parser("plugin", help="Manage the Hermes plugin")
    pls = pl.add_subparsers(dest="plugin_command", required=True)
    pi = pls.add_parser("install", help="Install the gadget plugin into a Hermes home")
    pi.add_argument("--hermes-home", help="Defaults to $HERMES_HOME or ~/.hermes")
    pi.add_argument("--link", action="store_true", help="Symlink instead of copy (plugin development)")
    pi.add_argument("--force", action="store_true")
    pi.set_defaults(func=cmd_plugin_install)

    pr = sub.add_parser("provision", help="Configure a board over its serial console")
    pr.add_argument("--port", required=True, help="USB serial port the board is plugged into, e.g. /dev/cu.usbmodem101 (macOS), /dev/ttyACM0 (Linux) or COM5")
    pr.add_argument("--baud", type=int, default=115200)
    pr.add_argument("--wifi-ssid")
    pr.add_argument("--wifi-pass")
    pr.add_argument("--server", help="ws://<hermes-host>:8765/gadget")
    pr.add_argument("--token")
    pr.add_argument("--name")
    pr.set_defaults(func=cmd_provision)

    w = sub.add_parser("wifi", help="The Wi-Fi networks a board has saved, over its serial console")
    ws = w.add_subparsers(dest="wifi_command", required=True)
    for name, text in (("list", "Show the saved networks in order"),
                       ("add", "Save a network last in the order; asks for its password without showing it"),
                       ("move", "Change a network's place in the order"),
                       ("forget", "Remove a network"),
                       ("join", "Put a network first and join it now"),
                       ("jump", "Join a network now without changing the order, and say how it went")):
        wp = ws.add_parser(name, help=text)
        if name != "list":
            wp.add_argument("ssid", help="The network's exact name")
        if name == "move":
            wp.add_argument("position", type=int, help="1 is tried first")
        if name == "add":
            wp.add_argument("--open", action="store_true", help="The network has no password")
        wp.add_argument("--port", required=True, help="USB serial port the board is plugged into, e.g. /dev/cu.usbmodem101 (macOS), /dev/ttyACM0 (Linux) or COM5")
        wp.add_argument("--baud", type=int, default=115200)
        wp.set_defaults(func=cmd_wifi)

    c = sub.add_parser("console", help="Interactive serial console for a board")
    c.add_argument("--port", required=True)
    c.add_argument("--baud", type=int, default=115200)
    c.set_defaults(func=cmd_console)

    dg = sub.add_parser("diag", help="Save a board's diagnostics report (for bug reports)")
    dg.add_argument("--port", required=True, help="USB serial port the board is plugged into, e.g. /dev/cu.usbmodem101 (macOS), /dev/ttyACM0 (Linux) or COM5")
    dg.add_argument("--baud", type=int, default=115200)
    dg.add_argument("--out", help="Report file (default: hermes-gadget-diag-<device>-<time>.txt)")
    dg.set_defaults(func=cmd_diag)

    f = sub.add_parser("face", help="Generate the face the device draws, from the mascot or your own art")
    f.add_argument("image", nargs="?",
                   help="A picture to make a face from. Omit to regenerate the shipped mascot.")
    f.add_argument("--mascot", action="store_true", help="Force the shipped mascot profile")
    f.add_argument("--out", help="Where to write the C++ (default: firmware/core/src/mascot_data.cpp)")
    f.add_argument("--preview", help="Contact sheet of the frames (default: build/face-preview.png, "
                                     "or build/mascot-preview.png for the mascot)")
    f.add_argument("--check", help="Your art with the feature marks on it (default: build/face-check.png; "
                                   "for the mascot, only when given)")
    f.add_argument("--report", action="store_true",
                   help="Print how many bits each frame changes against idle, per size")
    f.add_argument("--pick", action="store_true",
                   help="Open the picture in a window and click the eyes and mouth, to get the "
                        "flags for a run. Writes nothing.")
    f.add_argument("--mask", choices=("alpha", "bright", "dark"), default="alpha",
                   help="Where the ink is: alpha (the picture has transparency), bright (light art "
                        "on a dark background), dark (dark art on a light one). Generated images "
                        "and screenshots need bright or dark.")
    f.add_argument("--threshold", type=int, default=110, help="Ink cutoff, 0-255")
    f.add_argument("--crop", type=int, nargs=4, metavar=("X0", "Y0", "X1", "Y1"),
                   help="Crop first, in source pixels, then place the features: cropping moves the frame")
    f.add_argument("--plain", action="store_true", help="No blink, no talk: for logos and objects")
    f.add_argument("--blink", choices=("light", "dark"), default="light",
                   help="light: the eye is drawn light and the blink covers it. dark: the eye is a "
                        "shadow or a mask, so the blink darkens it.")
    f.add_argument("--face-x", type=float, default=0.50, help="Face centre across the outline")
    f.add_argument("--eye-line", type=float, default=0.40, help="Eye height down the outline")
    f.add_argument("--eye-span", type=float, default=0.22, help="Distance between eye centres")
    f.add_argument("--eye-size", type=float, default=0.05, help="Eye radius")
    f.add_argument("--eye-ratio", type=float, default=0.60, help="Eye height over its width")
    f.add_argument("--eye-left", type=float, nargs=4, metavar=("X", "Y", "W", "H"),
                   help="One eye by hand, as fractions of the outline; give both eyes or neither, "
                        "for a view where the two differ")
    f.add_argument("--eye-right", type=float, nargs=4, metavar=("X", "Y", "W", "H"),
                   help="The other eye, same fractions")
    f.add_argument("--eye-grow", type=float, default=1.0,
                   help="Scale the blink patch about its centre, when the eye is small in the frame")
    f.add_argument("--mouth-grow", type=float, default=1.0, help="Same for the mouth")
    f.add_argument("--mouth-x", type=float, default=None,
                   help="Mouth centre across, if it is not under the eyes")
    f.add_argument("--mouth-y", type=float, default=0.62, help="Mouth centre down the outline")
    f.add_argument("--mouth-w", type=float, default=0.10, help="Mouth width")
    f.add_argument("--mouth-h", type=float, default=0.045, help="Mouth height")
    f.add_argument("--ear-cup", type=float, nargs=2, default=(0.62, 0.30),
                   metavar=("X", "Y"), help="Where the listening waves start")
    f.add_argument("--think-dot", type=float, nargs=2, default=(0.82, 0.11),
                   metavar=("X", "Y"), help="Where the thinking dots go")
    f.set_defaults(func=cmd_face)

    u = sub.add_parser("pack-update", help="Make an update image for a device that isn't an ESP32 (HGIMG1)")
    u.add_argument("payload", help="What the device's port installs, such as its program")
    u.add_argument("--version", required=True, help="The version the device reports once it runs the payload")
    u.add_argument("--board", required=True, help="The board name the device sends in its hello")
    u.add_argument("--out", required=True, help="The image to write, for hermes gadget update")
    u.set_defaults(func=cmd_pack_update)

    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.WARNING,
                        format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    return int(args.func(args) or 0)
