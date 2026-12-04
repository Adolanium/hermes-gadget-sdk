"""What this plugin needs from Hermes Agent beyond the public plugin API.

The adapter imports a few gateway modules directly and overrides or calls
private members of ``BasePlatformAdapter`` (see "Where the SDK leans on
behavior that is not a formal API" in docs/hermes-integration.md). Hermes does
not promise any of them. This module names them in one place, and ``check()``
runs before the adapter is created so an incompatible Hermes fails with a
message that says what is missing and which Hermes the plugin was tested
against, instead of a traceback from deep inside the gateway.

``TESTED_HERMES_COMMIT`` is the Hermes Agent commit CI verifies the plugin
against (``.github/workflows/hermes.yml`` reads the same value). To move it,
run that workflow by hand against a release tag or ``main``. When it passes, put the commit it
printed here.
"""

from __future__ import annotations

import importlib
from typing import Callable

TESTED_HERMES_COMMIT = "a6d60eda2aa6d0bf59189a79647ca8e35600a141"  # v0.23.6

# Module -> names the plugin imports from it.
IMPORTS: dict[str, tuple[str, ...]] = {
    "agent.i18n": ("t",),
    "tools.tts_tool": ("text_to_speech_tool",),
    "gateway.config": ("Platform", "PlatformConfig", "HomeChannel", "persist_home_channel"),
    "gateway.pairing": ("PairingStore",),
    "gateway.platforms._shared": ("extra_or_secret", "get_scoped_secret"),
    "gateway.platforms.base": ("AudioFormat", "BasePlatformAdapter", "ExecApprovalPrompt", "SendResult",
                               "StreamingTTSHandle", "cache_audio_from_bytes_async", "cache_image_from_url", "build_auto_tts_output_path"),
    "gateway.platforms.event": ("MessageEvent", "MessageType"),
    "gateway.session_context": ("get_session_env",),
    "plugins.plugin_storage": ("plugin_data_dir",),
    "tools.slash_confirm": ("get_pending", "resolve"),
    "tools.approval": ("resolve_gateway_approval",),
}

# Private members of BasePlatformAdapter the adapter overrides or calls.
ADAPTER_HOOKS: tuple[str, ...] = (
    "_should_auto_tts_for_chat",
    "_wants_auto_tts",
    "_synthesize_auto_tts",
    "prepare_tts_text",
    "_auto_tts_disabled_chats",
    "_send_exec_approval_prompt",
    "_is_sender_authorized",
    "_set_fatal_error",
    "_mark_connected",
    "_mark_disconnected",
    "_wire_plugin_handlers",
)


def missing(resolve: Callable[[str], object] = importlib.import_module) -> list[str]:
    """What this Hermes lacks, as ``module``, ``module.name`` or ``BasePlatformAdapter.member``."""
    gaps: list[str] = []
    base = None
    for module_name, names in IMPORTS.items():
        try:
            module = resolve(module_name)
        except ImportError as exc:
            gaps.append(f"{module_name} ({exc})")
            continue
        for name in names:
            if not hasattr(module, name):
                gaps.append(f"{module_name}.{name}")
        if module_name == "gateway.platforms.base":
            base = getattr(module, "BasePlatformAdapter", None)
    if base is not None:
        # _auto_tts_disabled_chats is set per instance; the rest are class members.
        gaps.extend(f"BasePlatformAdapter.{hook}" for hook in ADAPTER_HOOKS
                    if hook != "_auto_tts_disabled_chats" and not hasattr(base, hook))
    return gaps


def check(resolve: Callable[[str], object] = importlib.import_module, *, adapter=None) -> None:
    """Raise with a clear message when this Hermes lacks something the plugin needs."""
    gaps = missing(resolve)
    if adapter is not None and not isinstance(getattr(adapter, "_auto_tts_disabled_chats", None), set):
        gaps.append("BasePlatformAdapter._auto_tts_disabled_chats")
    if gaps:
        raise RuntimeError(
            "This Hermes Agent lacks what the Hermes Gadget plugin relies on: " + ", ".join(gaps)
            + f". The plugin was tested against Hermes commit {TESTED_HERMES_COMMIT[:12]}; "
            "update the plugin (hermes plugins install) or run that Hermes.")


def approval_timeout_s() -> int:
    """Use Hermes's approval timeout, with its default on older versions."""
    try:
        from gateway.platforms.base_exec_approval import approval_timeout_seconds

        return int(approval_timeout_seconds())
    except (ImportError, TypeError, ValueError):
        return 300


def resolve_approval(session_key: str, choice: str, request_id: str | None) -> int:
    from tools import approval

    if request_id:
        resolve_card = getattr(approval, "resolve_gateway_approval_card", None)
        return resolve_card(session_key, choice, request_id) if resolve_card else 0
    return approval.resolve_gateway_approval(session_key, choice)


def approval_deny_only(session_key: str, request_id: str | None) -> None:
    if not request_id:
        return
    from tools import approval

    restrict_card = getattr(approval, "restrict_gateway_approval_card_to_deny", None)
    if restrict_card:
        restrict_card(session_key, request_id)
