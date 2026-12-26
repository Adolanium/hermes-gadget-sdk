"""``hermes gadget ...`` — inspect and manage gadgets from the Hermes host."""

from __future__ import annotations

import datetime as _dt
import re
import socket
import sys
import time
from pathlib import Path
from urllib.parse import quote

# The browser installer: flashes a board over USB and gives it Wi-Fi and this Hermes's address.
INSTALLER_URL = "https://adolanium.github.io/hermes-gadget-sdk/"
PAIR_TIMEOUT_S = 300
DIAG_TIMEOUT_S = 20.0  # the gateway's poll, then up to 8 s for the device
INTERPRET_TIMEOUT_S = 10.0


def _store():
    from plugins.plugin_storage import plugin_data_dir

    from .store import DeviceStore

    return DeviceStore(plugin_data_dir("gadget"))


def _pairing_store():
    from gateway.pairing import PairingStore

    return PairingStore()


def _lan_address() -> str:
    # Routing-table probe; nothing is sent.
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        try:
            s.connect(("192.0.2.1", 9))
            return s.getsockname()[0]
        except OSError:
            return "127.0.0.1"


def _gadget_extra() -> dict:
    try:
        from hermes_cli.config import load_config

        platforms = (load_config() or {}).get("platforms") or {}
        cfg = platforms.get("gadget") or {}
        return {"enabled": bool(cfg.get("enabled")), **(cfg.get("extra") or {})}
    except Exception:
        return {}


def device_url(extra: dict) -> str:
    """The URL devices on this network should use, from ``platforms.gadget.extra``."""
    host = extra.get("host") or "0.0.0.0"
    port = extra.get("port") or 8765
    path = "/" + str(extra.get("path") or "/gadget").strip("/")
    scheme = "wss" if extra.get("tls_cert") else "ws"
    shown = _lan_address() if host in ("0.0.0.0", "::", "") else host
    return f"{scheme}://{shown}:{port}{path}"


def installer_link(server: str) -> str:
    """The installer with this Hermes's address filled in. It rides in the fragment, which browsers
    never send to the web host."""
    return f"{INSTALLER_URL}#server={quote(server, safe='')}"


def _cmd_devices(args) -> None:
    devices = _store().devices()
    if not devices:
        print("No gadgets have connected yet.")
        return
    for device_id, rec in sorted(devices.items(), key=lambda kv: kv[1].get("name") or kv[0]):
        seen = rec.get("last_seen")
        when = _dt.datetime.fromtimestamp(seen).strftime("%Y-%m-%d %H:%M") if seen else "-"
        print(f"{device_id}  {rec.get('name') or '-':<24} {rec.get('board') or '-':<28} "
              f"{rec.get('firmware') or '-':<10} last seen {when}"
              + ("  waiting to pair" if rec.get("pending") else ""))
    print("\nApprove a new device: hermes gadget pair   |   Approved devices: hermes pairing list   |   "
          "Revoke: hermes pairing revoke gadget <device_id>")


def _match(store, ref: str):
    """The one enrolled device whose id or name is ``ref``, or None (after saying so)."""
    matches = [d for d, r in store.devices().items() if d == ref or (r.get("name") or "").lower() == ref.lower()]
    if len(matches) != 1:
        print(f"No single gadget matches {ref!r}. See: hermes gadget devices")
        return None
    return matches[0]


def _cmd_forget(args) -> None:
    store = _store()
    device_id = _match(store, args.device)
    if device_id is None:
        return
    store.forget(device_id)
    print(f"Forgot the key for {device_id}; the device will re-enroll on its next connection.")
    try:
        if _tiles().clear_widgets(device=device_id):
            print("Removed the widgets set for it. Widgets set for every gadget stay.")
    except OSError as exc:
        print(f"Could not remove the widgets set for it: {exc}")
    print(f"To also remove its chat approval: hermes pairing revoke gadget {device_id}")


def _version_key(version: str | None) -> tuple[int, ...] | None:
    """The leading MAJOR.MINOR.PATCH of a firmware version as numbers, or None when it has none."""
    found = re.match(r"(\d+)\.(\d+)\.(\d+)", version or "")
    return tuple(int(n) for n in found.groups()) if found else None


def _latest_firmware(rec: dict, name: str, board: str | None, force: bool) -> tuple[bytes, str] | None:
    """The newest release's app image for the device's board, or None when it already runs it or a newer one."""
    from . import releases

    if not board:
        sys.exit(f"{name} hasn't reported its board yet. It does the next time it connects.")
    try:
        manifest = releases.latest_manifest()
        build = releases.build_for(manifest, board)
        version = manifest["version"]
        current = rec.get("firmware")
        if not force:
            key, release = _version_key(current), _version_key(version)
            if key is None:
                sys.exit(f"{name}'s firmware version is unknown ({current or 'not reported'}). --force installs {version} anyway.")
            if release is None:
                sys.exit(f"The latest release's version ({version}) can't be compared with {name}'s {current}. --force installs it anyway.")
            if current == version:
                print(f"{name} already runs {version}, the latest release. --force installs it again.")
                return None
            if key >= release:
                print(f"{name} runs {current}, at least as new as the latest release ({version}). --force installs {version} anyway.")
                return None
        print(f"Downloading firmware {version} for {build.get('title') or board}...")
        return releases.download_app(manifest, build), f"Release {version}"
    except releases.ReleaseError as exc:
        sys.exit(str(exc))


def _cmd_update(args) -> None:
    from .ota import UpdateError, UpdateQueue, inspect_image

    if bool(args.image) == bool(args.latest):
        sys.exit("Give either a firmware image or --latest.")
    store = _store()
    device_id = _match(store, args.device)
    if device_id is None:
        sys.exit(1)
    rec = store.devices()[device_id]
    name, board = rec.get("name") or device_id, rec.get("board")
    if args.latest:
        found = _latest_firmware(rec, name, board, args.force)
        if found is None:
            return
        data, source = found
    else:
        source = args.image
        try:
            data = Path(args.image).read_bytes()
        except OSError as exc:
            sys.exit(f"Can't read {source}: {exc}")
    try:
        image = inspect_image(data)
    except UpdateError as exc:
        sys.exit(f"{source} can't be installed: {exc.message}")
    if image.board and board and image.board != board:
        sys.exit(f"{source} is built for {image.board}, but {name} is {board}.")

    queue = UpdateQueue(store.path.parent)
    queue.stage(device_id, image)
    print(f"Staged firmware {image.version} ({image.size // 1024} KB) for {name} ({device_id}).")
    if args.no_wait:
        print("The gateway installs it when the device is online.")
        return
    print("Waiting for the gateway to install it. Ctrl+C stops waiting; the update stays staged.")
    deadline, last = time.monotonic() + args.timeout, None
    while time.monotonic() < deadline:
        status = queue.status(device_id) or {}
        state = status.get("state")
        line = {
            "sending": f"  sending: {status.get('sent', 0) * 100 // max(1, status.get('size', 1))}%",
            "retrying": f"  {status.get('error')}; trying again when the device is back",
        }.get(state)
        if line and line != last:
            print(line)
            last = line
        if state == "done":
            print(f"Installed {status.get('version') or image.version}. {name} restarts into it and keeps it "
                  "once it reaches Hermes again.")
            return
        if state == "failed":
            sys.exit(f"The update failed: {status.get('error')}")
        time.sleep(1)
    print("Still waiting. The update stays staged and installs once the gateway sees the device online.")


def _cmd_bot_chat(args) -> None:
    """Put a gadget in a profile's Bot Chat, where that profile can message the other Bots."""
    from . import status as live_status
    from .botchat import BOT_CHAT_TITLE, REQUEST_TTL_S, HOOK_HINT, BotChatQueue, bot_chat_row

    store = _store()
    device_id = _match(store, args.device)
    if device_id is None:
        sys.exit(1)
    name = store.devices()[device_id].get("name") or device_id
    profile = args.profile
    extra = _gadget_extra()
    try:
        from hermes_cli.profiles import get_profile_dir

        home = Path(get_profile_dir(profile))
    except Exception as exc:
        sys.exit(f"Can't find profile {profile!r}: {exc}")
    if not home.is_dir():
        sys.exit(f"There is no profile {profile!r}. See: hermes profile list")
    row = bot_chat_row(home / "state.db")
    if row is None:
        sys.exit(f"Profile {profile!r} has no {BOT_CHAT_TITLE!r} yet. Add it as a Bot in Hermes Desktop's Bots pane, or "
                 f"run: hermes -p {profile} chat -c \"{BOT_CHAT_TITLE}\" --create-if-missing")
    admins = {str(a).strip() for a in (extra.get("allow_admin_from") or []) if str(a).strip()}
    if device_id not in admins:
        sys.exit(f"Hermes lets a gadget take over a Bot Chat only when the gadget is an admin of the gadget "
                 f"platform. Add it in the default profile's config.yaml, then restart the gateway:\n\n"
                 f"  platforms:\n    gadget:\n      extra:\n        allow_admin_from: [{device_id}]\n\n"
                 f"With that list set, other gadgets keep only /help and /whoami; add "
                 f"user_allowed_commands: [new, stop] so they can still start a new conversation.")
    if profile != "default":
        offered = extra.get("profiles")
        offers = (isinstance(offered, str) and offered.strip().lower() == "all") or (
            isinstance(offered, list) and profile in {str(p).strip() for p in offered})
        if not offers:
            sys.exit(f"{name} can only talk to {profile!r} when the gadget offers it: add it to "
                     f"platforms.gadget.extra.profiles (or set profiles: all). {HOOK_HINT}")
    # Already there only when the Bot Chat is on the device's chat for that profile AND the device is on
    # that profile now (the gateway's live status): a device that moved on is switched back.
    live = live_status.read(store.path.parent)["devices"].get(device_id) or {}
    if row.get("source") == "gadget" and row.get("chat_id") == device_id and live.get("profile") == profile:
        print(f"{name} is already in {profile}'s {BOT_CHAT_TITLE}.")
        return

    queue = BotChatQueue(store.path.parent)
    request_id = queue.request(device_id, profile)
    print(f"Asked the gateway to move {profile}'s {BOT_CHAT_TITLE} onto {name}. It runs once {name} is "
          f"online and idle; this waits {int(args.timeout)} s, and the gateway keeps the request for "
          f"{REQUEST_TTL_S // 60} minutes. Ctrl+C stops waiting.")
    deadline, chat_id = time.monotonic() + args.timeout, None
    while time.monotonic() < deadline:
        status = queue.status(device_id) or {}
        if status.get("id") != request_id:  # nothing yet, or another run's report
            time.sleep(1)
            continue
        if status.get("state") == "failed":
            sys.exit(f"It didn't work: {status.get('error')}")
        if status.get("state") == "sent":
            chat_id = status.get("chat_id")
            row = bot_chat_row(home / "state.db") or {}
            if row.get("chat_id") == chat_id and row.get("source") == "gadget":
                print(f"Done: {name} on {profile} now talks in {profile}'s {BOT_CHAT_TITLE}. Ask it to talk to "
                      f"the other Bots, e.g. \"ask the others what they think\". Hermes Desktop shows the same "
                      f"conversation.")
                return
        time.sleep(1)
    if chat_id is None:
        sys.exit(f"Stopped waiting: {name} wasn't online and idle within {int(args.timeout)} s. The gateway "
                 f"still serves the request when it is, until {REQUEST_TTL_S // 60} minutes after this run began; "
                 f"running the command again replaces it with a new attempt.")
    sys.exit(f"The command reached {name}, but {profile}'s {BOT_CHAT_TITLE} didn't move. The reply on the gadget "
             f"says why; often {profile} hasn't approved the gadget yet (hermes -p {profile} pairing list). "
             f"'hermes logs' has the gateway's side.")


def _cmd_diag(args) -> None:
    from .desk import Desk

    store = _store()
    device_id = _match(store, args.device)
    if device_id is None:
        sys.exit(1)
    desk = Desk(store.path.parent)
    try:
        req = desk.post(device_id, "diag")
    except ValueError as exc:
        sys.exit(f"Can't ask for a report: {exc}")
    print("Asking the gateway for the report...")
    outcome = desk.wait(req, DIAG_TIMEOUT_S)
    if not outcome.get("ok"):
        sys.exit(str(outcome.get("error") or "The report could not be taken."))
    path = Path(args.out) if args.out else Path(str(outcome.get("file") or "hermes-gadget-diag.txt"))
    try:
        path.write_text(str(outcome.get("text") or ""), encoding="utf-8")
    except OSError as exc:
        sys.exit(f"Can't save the report to {path}: {exc}")
    print(f"Saved the report to {path}. Attach it when you open an issue.")


def _shown(text) -> str:
    """Text from a gadget, without what a terminal would act on."""
    return "".join(c if c.isprintable() else "?" for c in str(text))


def _cmd_wifi(args) -> None:
    """List, reorder or forget a connected gadget's saved Wi-Fi networks."""
    from .desk import Desk

    store = _store()
    device_id = _match(store, args.device)
    if device_id is None:
        sys.exit(1)
    desk = Desk(store.path.parent)
    try:
        req = desk.post(device_id, "wifi", op=args.wifi_command, ssid=getattr(args, "ssid", ""),
                        to=getattr(args, "position", None))
    except ValueError as exc:
        sys.exit(f"Can't do that: {exc}")
    outcome = desk.wait(req, DIAG_TIMEOUT_S)
    if not outcome.get("ok"):
        sys.exit(_shown(outcome.get("error") or "The gadget didn't answer."))
    states = {"connected": "connected", "in_range": "in range", "away": "away",
              "passed_over": "skipped for now", "joining": "joining"}
    networks = outcome.get("networks")
    networks = [n for n in networks if isinstance(n, dict)] if isinstance(networks, list) else []
    for n, network in enumerate(networks, 1):
        state = states.get(str(network.get("state")), "")
        if type(network.get("rssi")) is int:
            state += f", {network['rssi']} dBm"
        if network.get("error"):
            state += f", last join failed {_shown(network.get('error_s_ago', '?'))} s ago: {_shown(network['error'])}"
        print(f"{n}. {_shown(network.get('ssid'))}" + (f"  ({state})" if state else ""))
    if not networks:
        print("No saved networks.")
    if args.wifi_command == "list":
        print("Add a network over USB (hermes-gadget wifi add) or with Wi-Fi setup in the gadget's settings.")


def _cmd_interpret(args) -> None:
    """Turn a connected gadget into an interpreter between two languages, or back."""
    from .desk import Desk

    store = _store()
    device_id = _match(store, args.device)
    if device_id is None:
        sys.exit(1)
    name = store.devices()[device_id].get("name") or device_id
    langs = list(args.languages)
    off = [word.lower() for word in langs] == ["off"]
    if not off and len(langs) != 2:
        sys.exit("Give two languages, e.g. hermes gadget interpret kitchen es en, or 'off' to stop.")
    desk = Desk(store.path.parent)
    try:
        req = (desk.post(device_id, "interpret", off=True) if off
               else desk.post(device_id, "interpret", a=langs[0], b=langs[1]))
    except ValueError as exc:
        sys.exit(f"Can't start the interpreter: {exc}")
    outcome = desk.wait(req, INTERPRET_TIMEOUT_S)
    if not outcome.get("ok"):
        sys.exit(str(outcome.get("error") or "The gateway refused."))
    if off:
        print(f"{name} is no longer interpreting." if outcome.get("was_on") else f"{name} was not interpreting.")
        return
    print(f"{name} is interpreting: {outcome.get('label')}. Hold its talk control and speak; it "
          + ("says and shows" if outcome.get("speaks") else "shows") + " the translation.")
    print("The speakers take turns, the first language first. A short press of CANCEL on the gadget "
          "switches who speaks next.")
    if not outcome.get("speaks"):
        print("This gadget does not speak (no speaker, or voice is off): a translation in a script its "
              "screen can't draw is lost.")
    if not outcome.get("draws"):
        print("This gadget's firmware doesn't draw the interpreter screen: translations appear as replies, "
              "and only this command switches who speaks next.")
    print(f"Stop with: hermes gadget interpret {args.device} off   (or hold CANCEL on the gadget)")


def _cmd_info(args) -> None:
    extra = _gadget_extra()
    url = device_url(extra)
    print(f"platform enabled : {extra.get('enabled', False)}")
    print(f"device URL       : {url}")
    print(f"device registry  : {_store().path}")
    if not extra.get("enabled"):
        print("\nEnable it with:  hermes gateway setup   (or: hermes config set platforms.gadget.enabled true, "
              "then restart the gateway)")
    print(f"\nSet up a device from Chrome or Edge:  {installer_link(url)}")
    print(f"Or on the device's serial console:     set server {url}")


def _waiting_devices(approvals) -> list[tuple[str, dict, str]]:
    """Devices showing a pairing code that Hermes hasn't approved yet: (device id, record, code).

    The gateway records each code as Hermes issues it; a fresh store is read on every call because
    the gateway writes it from another process.
    """
    store = _store()
    waiting = []
    for device_id, rec in sorted(store.devices().items()):
        pending = store.pairing_for(device_id)
        if pending and not approvals.is_approved("gadget", device_id):
            waiting.append((device_id, rec, pending[0]))
    return waiting


def _confirm(question: str) -> bool:
    try:
        return input(f"{question} [Y/n] ").strip().lower() in ("", "y", "yes")
    except EOFError:
        return False


def _cmd_pair(args) -> None:
    approvals = _pairing_store()
    deadline = time.monotonic() + args.timeout
    announced = False
    while True:
        waiting = _waiting_devices(approvals)
        if waiting:
            break
        if time.monotonic() >= deadline:
            sys.exit("No gadget asked to pair. Check that it shows a pairing code and that the gateway is "
                     "running (hermes gadget info).")
        if not announced:
            print("Waiting for a gadget to show a pairing code. Ctrl+C stops waiting.")
            announced = True
        time.sleep(1)

    if args.device:
        chosen = [w for w in waiting
                  if w[0] == args.device or (w[1].get("name") or "").lower() == args.device.lower()]
        if not chosen:
            sys.exit(f"{args.device} is not waiting to pair. Waiting: "
                     + ", ".join(f"{rec.get('name') or device_id} ({device_id})" for device_id, rec, _ in waiting))
        waiting = chosen
    if args.yes and len(waiting) > 1:
        # Blind approval admits one device, not whoever happens to be asking.
        sys.exit("More than one gadget is waiting to pair; say which one:\n"
                 + "\n".join(f"  hermes gadget pair --yes {device_id}   # {rec.get('name') or '-'}, code {code}"
                             for device_id, rec, code in waiting))
    approved = 0
    for device_id, rec, code in waiting:
        name = rec.get("name") or device_id
        label = f"{name} ({device_id}{', ' + rec['board'] if rec.get('board') else ''})"
        if not args.yes and not _confirm(f"Approve {label}, showing code {code}?"):
            print(f"Left {name} unapproved.")
            continue
        if approvals.approve_code("gadget", code) is None:
            print(f"Hermes didn't accept the code for {name}: it may have expired. The device gets a new one "
                  "when it reconnects.")
            continue
        print(f"Approved {name}. It shows Ready within a few seconds.")
        approved += 1
    if not approved:
        sys.exit(1)


def _tiles():
    from plugins.plugin_storage import plugin_data_dir

    from .dashboard import TileStore

    return TileStore(plugin_data_dir("gadget"))


def _cmd_tile(args) -> None:
    tiles = _tiles()
    if args.tile_command == "set":
        try:
            tiles.set(args.name, args.value, state=args.state, label=args.label, ttl_s=args.ttl)
        except ValueError as exc:
            sys.exit(str(exc))
        print(f"Set {args.name}: {args.value}" + (f" ({args.state})" if args.state else "")
              + ". Gadgets showing the dashboard update within a few seconds.")
    elif args.tile_command == "clear":
        if not args.name and not args.all:
            sys.exit("Give a tile name, or --all.")
        if tiles.clear(None if args.all else args.name):
            print("Cleared " + ("every tile." if args.all else f"{args.name}."))
        else:
            print("No such tile." if args.name else "There were no tiles.")
    else:
        shown = tiles.tiles()
        if not shown:
            print("No tiles. Add one: hermes gadget tile set nas up --state ok")
        for tile in shown:
            print(f"{tile['id']:<16} {tile['label']:<16} {tile['value']:<16} {tile.get('state', '-')}")


def _widget_kind(args) -> str:
    """The widget kind the options given describe; exits when they describe none, or two."""
    kinds = [kind for kind, given in (("value", args.value is not None), ("progress", args.percent is not None),
                                      ("list", bool(args.item)), ("headline", args.title is not None)) if given]
    if len(kinds) != 1:
        sys.exit("Give one of --value, --percent, --item or --title: it decides what the widget shows.")
    return kinds[0]


def _cmd_widget(args) -> None:
    from .dashboard import ALL_DEVICES, widget_summary

    tiles = _tiles()
    device, where = None, "every gadget"
    if getattr(args, "device", None):
        store = _store()
        device = _match(store, args.device)
        if device is None:
            sys.exit(1)
        where = store.devices()[device].get("name") or device
    if args.widget_command == "set":
        try:
            widget = tiles.set_widget(
                args.name, _widget_kind(args), device=device, label=args.label, value=args.value, unit=args.unit,
                percent=args.percent, items=args.item, title=args.title, text=args.text, state=args.state,
                ttl_s=args.ttl)
        except (ValueError, OSError) as exc:
            sys.exit(str(exc))
        print(f"Set {args.name} ({widget['kind']}) for {where}: {widget_summary(widget)}. "
              "Connected gadgets get it within a few seconds.")
    elif args.widget_command == "clear":
        if not args.name and not args.all:
            sys.exit("Give a widget name, or --all.")
        if tiles.clear_widgets(None if args.all else args.name, device=device):
            print("Cleared " + (f"every widget set for {where}." if args.all else f"{args.name} for {where}."))
        else:
            print(f"No such widget is set for {where}." if args.name else f"No widgets were set for {where}.")
    else:
        scopes = tiles.widget_scopes()
        if not scopes:
            print("No widgets. Add one: hermes gadget widget set office --value 21.5 --unit C --label Office")
        names = {d: r.get("name") or d for d, r in _store().devices().items()} if set(scopes) - {ALL_DEVICES} else {}
        for scope, widgets in scopes.items():
            target = "all" if scope == ALL_DEVICES else names.get(scope, scope)
            for w in widgets:
                print(f"{w['id']:<16} {w['kind']:<9} {target:<14} {w['label']:<16} {widget_summary(w):<20} "
                      f"{w.get('state', '-')}")


def setup_argparse(parser) -> None:
    subs = parser.add_subparsers(dest="gadget_command")
    subs.add_parser("devices", aliases=["ls"], help="List gadgets that have enrolled with this Hermes")
    forget = subs.add_parser("forget", help="Forget a gadget's key so it can re-enroll (after a factory reset)")
    forget.add_argument("device", help="Device id or name")
    subs.add_parser("info", help="Show the URL devices should connect to, and the installer link")
    pair = subs.add_parser("pair", help="Approve a gadget that shows a pairing code")
    pair.add_argument("device", nargs="?", help="Only this gadget (id or name); needed with --yes when several wait")
    pair.add_argument("--yes", "-y", action="store_true", help="Approve without asking")
    pair.add_argument("--timeout", type=float, default=PAIR_TIMEOUT_S,
                      help=f"Seconds to wait for a gadget to ask (default {PAIR_TIMEOUT_S})")
    update = subs.add_parser("update", help="Install new firmware on a gadget over the air")
    update.add_argument("device", help="Device id or name")
    update.add_argument("image", nargs="?",
                        help="The firmware image: firmware.bin from a build, or a release's -app.bin")
    update.add_argument("--latest", action="store_true",
                        help="Download the newest release's firmware for the device's board instead")
    update.add_argument("--force", action="store_true",
                        help="With --latest, install even if the device runs that version, a newer one, or an unknown one")
    update.add_argument("--no-wait", action="store_true", help="Stage it and return; the gateway installs it")
    update.add_argument("--timeout", type=float, default=600, help="Seconds to wait for the install (default 600)")
    bot = subs.add_parser("bot-chat", help="Put a gadget in a profile's Bot Chat, so that profile can message "
                                           "the other Bots (Hermes Bot Mode)")
    bot.add_argument("device", help="Device id or name")
    bot.add_argument("profile", nargs="?", default="default", help="The profile that leads (default: default)")
    bot.add_argument("--timeout", type=float, default=60, help="Seconds to wait for the result (default 60)")
    wifi = subs.add_parser("wifi", help="A connected gadget's saved Wi-Fi networks: list, reorder, forget")
    wifi_subs = wifi.add_subparsers(dest="wifi_command", required=True)
    for name, text in (("list", "Show the saved networks in order"),
                       ("move", "Change a network's place in the order"),
                       ("forget", "Remove a network the gadget isn't on")):
        w = wifi_subs.add_parser(name, help=text)
        w.add_argument("device", help="Device id or name")
        if name != "list":
            w.add_argument("ssid", help="The network's exact name, as list shows it")
        if name == "move":
            w.add_argument("position", type=int, help="1 is tried first")

    diag = subs.add_parser("diag", help="Save a connected gadget's diagnostics report, without a USB cable")
    diag.add_argument("device", help="Device id or name")
    diag.add_argument("--out", help="Where to save it (default: hermes-gadget-diag-<device>-<time>.txt here)")
    interp = subs.add_parser("interpret", help="Make a gadget interpret between two languages: it says and shows "
                                               "each thing said to it in the other one")
    interp.add_argument("device", help="Device id or name")
    interp.add_argument("languages", nargs="+", metavar="language",
                        help="Two languages, the one spoken first first (codes such as es en, or English names); "
                             "or 'off' to stop")
    tile = subs.add_parser("tile", help="Set the status tiles the gadget dashboard shows")
    tile_subs = tile.add_subparsers(dest="tile_command")
    tile_set = tile_subs.add_parser("set", help="Add a tile or change its value")
    tile_set.add_argument("name", help="The tile's name, e.g. nas")
    tile_set.add_argument("value", help="What it shows, e.g. up")
    tile_set.add_argument("--state", choices=["ok", "warn", "bad"], help="Colours its dot: green, yellow or red")
    tile_set.add_argument("--label", help="Text to show instead of the name")
    tile_set.add_argument("--ttl", type=float, help="Seconds until it disappears unless set again")
    tile_clear = tile_subs.add_parser("clear", help="Remove a tile")
    tile_clear.add_argument("name", nargs="?", help="The tile to remove")
    tile_clear.add_argument("--all", action="store_true", help="Remove every tile")
    tile_subs.add_parser("list", help="Show the tiles")
    widget = subs.add_parser("widget", help="Set the full-screen widgets a gadget pages through from its home screen")
    widget_subs = widget.add_subparsers(dest="widget_command")
    widget_set = widget_subs.add_parser(
        "set", help="Add a widget or replace it. One of --value, --percent, --item and --title picks its kind")
    widget_set.add_argument("name", help="The widget's name, e.g. office")
    widget_set.add_argument("--value", help="A big value, e.g. 21.5")
    widget_set.add_argument("--unit", help="With --value: its unit, e.g. C")
    widget_set.add_argument("--percent", type=float, help="A progress bar, 0 to 100")
    widget_set.add_argument("--item", action="append", help="A line of a short list; up to four")
    widget_set.add_argument("--title", help="The first line of a two-line headline")
    widget_set.add_argument("--text", help="With --title: the second line")
    widget_set.add_argument("--label", help="The small heading; the name by default")
    widget_set.add_argument("--state", choices=["ok", "warn", "bad"], help="Colours it green, yellow or red")
    widget_set.add_argument("--ttl", type=float, help="Seconds until it disappears unless set again")
    widget_clear = widget_subs.add_parser("clear", help="Remove a widget")
    widget_clear.add_argument("name", nargs="?", help="The widget to remove")
    widget_clear.add_argument("--all", action="store_true", help="Remove every widget")
    for sub in (widget_set, widget_clear):
        sub.add_argument("--device", help="Only this gadget (id or name); every gadget without it")
    widget_subs.add_parser("list", help="Show the widgets")
    parser.set_defaults(func=handle)


_COMMANDS = {"devices": _cmd_devices, "ls": _cmd_devices, "forget": _cmd_forget, "info": _cmd_info,
             "pair": _cmd_pair, "update": _cmd_update, "diag": _cmd_diag, "wifi": _cmd_wifi, "tile": _cmd_tile, "widget": _cmd_widget, "interpret": _cmd_interpret, "bot-chat": _cmd_bot_chat}


def handle(args) -> None:
    command = _COMMANDS.get(getattr(args, "gadget_command", None) or "info")
    command(args)
