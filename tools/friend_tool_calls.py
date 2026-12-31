"""Pure-stdlib, thread-safe tool-call validator mirroring C++ v1.7.0 for AzerothFriend."""

from __future__ import annotations

import json
import math
import re
import threading
import time
from typing import Any, Dict, Mapping, Optional, Tuple, Union

ALLOWED_TOOLS: Tuple[str, ...] = (
    "invite_to_party",
    "buff_player",
    "challenge_duel",
    "offer_trade",
    "share_quest",
    "hearth_to_inn",
    "set_camp",
    "send_mail_thank_you",
)

_ALLOWED_TOOLS_SET = frozenset(ALLOWED_TOOLS)

# Backward-compatible aliases normalized to canonical C++ tool names.
_TOOL_ALIASES: Dict[str, str] = {
    "send_mail_thankyou": "send_mail_thank_you",
}

COMBAT_BLOCKED_TOOLS = frozenset(
    (
        "hearth_to_inn",
        "set_camp",
        "offer_trade",
        "challenge_duel",
    )
)

MAX_NOTE_LEN = 140

_STRIP_NOTE_RE = re.compile(r"[\x00-\x1f\x7f|]")

_TOOL_DESCRIPTIONS: Dict[str, str] = {
    "invite_to_party": "Invite a player to join your party.",
    "buff_player": "Cast a helpful class buff on a friendly player.",
    "challenge_duel": "Challenge a nearby player to a friendly duel (out of combat only).",
    "offer_trade": "Open a trade window with a nearby player (out of combat only).",
    "share_quest": "Share an eligible active quest with a party member.",
    "hearth_to_inn": "Use your hearthstone to return to your bound inn (out of combat only).",
    "set_camp": "Set up camp to rest nearby (out of combat only).",
    "send_mail_thank_you": "Send a short thank-you note by in-game mail.",
}


def _sanitize_note(note: Any) -> str:
    """Strip control characters, newlines, and pipes; cap at MAX_NOTE_LEN characters."""
    if note is None:
        return ""
    text = note if isinstance(note, str) else str(note)
    cleaned = _STRIP_NOTE_RE.sub("", text).strip()
    return cleaned[:MAX_NOTE_LEN]


def _coerce_non_negative_int(value: Any) -> Optional[int]:
    """Return a non-negative int (rejecting bools/floats/invalid strings), or None."""
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value if value >= 0 else None
    if isinstance(value, str):
        stripped = value.strip()
        if stripped.isdigit():
            return int(stripped)
    return None


class ToolCallValidator:
    """Thread-safe allowlist, combat-gate, and per-(bot_guid, tool_name) cooldown validator."""

    def __init__(self, cooldown_s: float = 30.0) -> None:
        cd = float(cooldown_s)
        if not math.isfinite(cd) or cd < 0.0:
            raise ValueError("cooldown_s must be a finite non-negative number")
        self._cooldown_s = cd
        self._lock = threading.RLock()
        self._last_used: Dict[Tuple[int, str], float] = {}
        self._accepted = 0
        self._rejected = 0

    def _reject(self, reason: str) -> Tuple[bool, Dict[str, Any], str]:
        with self._lock:
            self._rejected += 1
        return False, {}, reason

    def validate_and_record(
        self,
        bot_guid: int,
        tool_name: str,
        *,
        target_guid: int = 0,
        note: str = "",
        in_combat: bool = False,
        now: Optional[float] = None,
    ) -> Tuple[bool, Dict[str, Any], str]:
        """Validate a single tool call and record its cooldown timestamp if accepted."""
        bot_id = _coerce_non_negative_int(bot_guid)
        if bot_id is None:
            return self._reject("invalid_bot_guid")

        if not isinstance(tool_name, str):
            return self._reject("invalid_tool_name")
        name = tool_name.strip()
        name = _TOOL_ALIASES.get(name, name)
        if not name or name not in _ALLOWED_TOOLS_SET:
            return self._reject(f"disallowed_tool:{name}")

        if in_combat and name in COMBAT_BLOCKED_TOOLS:
            return self._reject(f"combat_blocked:{name}")

        target_id = _coerce_non_negative_int(target_guid)
        if target_id is None:
            return self._reject("invalid_target_guid")

        clean_note = _sanitize_note(note)

        ts = time.monotonic() if now is None else float(now)
        if not math.isfinite(ts):
            return self._reject("invalid_timestamp")

        key = (bot_id, name)
        with self._lock:
            if self._cooldown_s > 0.0 and key in self._last_used:
                elapsed = ts - self._last_used[key]
                if elapsed < self._cooldown_s:
                    remaining = self._cooldown_s - elapsed
                    self._rejected += 1
                    return False, {}, f"cooldown_active:{name}:{remaining:.1f}s"

            self._last_used[key] = ts
            self._accepted += 1

        payload: Dict[str, Any] = {
            "bot_guid": bot_id,
            "tool": name,
            "target_guid": target_id,
            "note": clean_note,
            "ts": ts,
        }
        return True, payload, "ok"

    def build_tool_prompt_list(self) -> str:
        """Return a prompt-ready list of allowed tools and their combat restrictions."""
        lines = ["Allowed tools (closed allowlist):"]
        for name in ALLOWED_TOOLS:
            desc = _TOOL_DESCRIPTIONS.get(name, "")
            tag = " [blocked in combat]" if name in COMBAT_BLOCKED_TOOLS else ""
            lines.append(f"- {name}{tag}: {desc}")
        return "\n".join(lines)

    def stats(self) -> Dict[str, Any]:
        """Return a snapshot of validator counters and cooldown configuration."""
        with self._lock:
            return {
                "accepted": self._accepted,
                "rejected": self._rejected,
                "cooldown_s": self._cooldown_s,
            }


def parse_and_validate_tool_call(
    raw_obj: Union[str, Mapping[str, Any]],
    validator: ToolCallValidator,
    *,
    bot_guid: int,
    in_combat: bool = False,
    now: Optional[float] = None,
) -> Tuple[bool, Dict[str, Any], str]:
    """Parse a JSON string or dict tool call and validate it via ``validator``."""
    obj: Any
    if isinstance(raw_obj, str):
        try:
            obj = json.loads(raw_obj)
        except (ValueError, TypeError):
            return validator._reject("invalid_json")
    elif isinstance(raw_obj, Mapping):
        obj = raw_obj
    else:
        return validator._reject("invalid_payload_type")

    if not isinstance(obj, Mapping):
        return validator._reject("payload_not_object")

    has_tool = "tool" in obj and obj["tool"] is not None
    has_tool_name = "tool_name" in obj and obj["tool_name"] is not None
    if has_tool and has_tool_name and obj["tool"] != obj["tool_name"]:
        return validator._reject("conflicting_tool_keys")

    raw_tool = obj.get("tool") if has_tool else obj.get("tool_name")
    if not isinstance(raw_tool, str):
        return validator._reject("missing_tool_name")

    raw_target = obj.get("target_guid", 0)
    if raw_target is None:
        raw_target = 0

    raw_note = obj.get("note", "")
    if raw_note is None:
        raw_note = ""

    return validator.validate_and_record(
        bot_guid,
        raw_tool,
        target_guid=raw_target,
        note=raw_note,
        in_combat=in_combat,
        now=now,
    )
