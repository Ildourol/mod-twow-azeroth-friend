"""Thread-safe companion diary, hourly quota tracker, and voice bridge hook.

Pure Python 3 stdlib module mirroring the C++ v1.6.0 design for
`mod-twow-azeroth-friend`:
- `CompanionDiary`: bounded per-bot diary with strict `peer_guid` isolation,
  lowest-importance oldest-first eviction, deterministic condensation, and
  compact prompt context formatting.
- `HourlyQuotaTracker`: sliding 1-hour per-bot and per-player rate limits
  (`0` means unlimited).
- `VoiceBridgeHook`: optional proximity-voice emission hook that never leaks
  `private` or `whisper` messages.
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass
import threading
import time
from typing import Any, Callable, Deque, Dict, Iterable, List, Optional, Tuple

DIARY_MOODS: Tuple[str, ...] = (
    "determined",
    "cautious",
    "cheerful",
    "weary",
    "proud",
    "frustrated",
    "neutral",
)

DIARY_TYPES: Tuple[str, ...] = (
    "dungeon_run",
    "boss_kill",
    "wipe",
    "quest_arc",
    "social",
    "logout_reflection",
    "condensed",
)

_MAX_TITLE_LEN = 64
_MAX_BODY_LEN = 360
_MAX_ZONE_LEN = 64
_MAX_TAGS_LEN = 96
_HOUR_SECONDS = 3600.0
_PRIVATE_AUDIENCES = frozenset({"private", "whisper"})

_MOOD_BY_OUTCOME: Dict[str, str] = {
    "boss_kill": "proud",
    "victory": "proud",
    "win": "proud",
    "loot": "proud",
    "achievement": "proud",
    "dungeon_run": "determined",
    "raid": "determined",
    "quest_arc": "determined",
    "quest": "determined",
    "progress": "determined",
    "wipe": "frustrated",
    "death": "frustrated",
    "defeat": "frustrated",
    "fail": "frustrated",
    "failure": "frustrated",
    "near_wipe": "cautious",
    "ambush": "cautious",
    "danger": "cautious",
    "warning": "cautious",
    "retreat": "cautious",
    "social": "cheerful",
    "chat": "cheerful",
    "party": "cheerful",
    "greeting": "cheerful",
    "celebration": "cheerful",
    "logout_reflection": "weary",
    "rest": "weary",
    "tired": "weary",
    "long_run": "weary",
    "logout": "weary",
}


def _strip_control_chars(text: Any) -> str:
    """Remove ASCII control characters and collapse surrounding whitespace."""
    if text is None:
        return ""
    raw = str(text)
    cleaned_chars: List[str] = []
    for ch in raw:
        code = ord(ch)
        if code < 32 or code == 127:
            cleaned_chars.append(" ")
        else:
            cleaned_chars.append(ch)
    return " ".join("".join(cleaned_chars).split())


def _clamp_int(value: Any, minimum: int, maximum: int, default: int) -> int:
    try:
        num = int(value)
    except (TypeError, ValueError):
        return default
    if num < minimum:
        return minimum
    if num > maximum:
        return maximum
    return num


@dataclass
class DiaryEntry:
    """Single companion diary entry."""

    id: int
    bot_guid: int
    peer_guid: int
    timestamp: float
    zone_name: str
    mood: str
    entry_type: str
    importance: int
    tags: str
    title: str
    body: str


class CompanionDiary:
    """Thread-safe, bounded per-bot diary with strict `peer_guid` isolation."""

    def __init__(self, max_entries_per_bot: int = 48) -> None:
        self._lock = threading.RLock()
        self._max_entries_per_bot = max(1, int(max_entries_per_bot))
        self._next_id = 1
        self._entries_by_bot: Dict[int, List[DiaryEntry]] = {}
        self._added_count = 0
        self._condensed_count = 0
        self._pruned_count = 0

    def add_entry(
        self,
        bot_guid: int,
        *,
        peer_guid: int = 0,
        zone_name: str = "",
        mood: str = "neutral",
        entry_type: str = "social",
        importance: int = 2,
        tags: str = "",
        title: str = "",
        body: str = "",
        now_ts: Optional[float] = None,
    ) -> DiaryEntry:
        """Add a diary entry, sanitizing fields and evicting lowest-importance oldest first."""
        bot_key = int(bot_guid)
        peer_key = int(peer_guid)
        ts = time.time() if now_ts is None else float(now_ts)

        clean_zone = _strip_control_chars(zone_name)[:_MAX_ZONE_LEN]
        clean_tags = _strip_control_chars(tags)[:_MAX_TAGS_LEN]
        clean_title = _strip_control_chars(title)[:_MAX_TITLE_LEN]
        clean_body = _strip_control_chars(body)[:_MAX_BODY_LEN]

        norm_mood = _strip_control_chars(mood).lower()
        if norm_mood not in DIARY_MOODS:
            norm_mood = "neutral"

        norm_type = _strip_control_chars(entry_type).lower()
        if norm_type not in DIARY_TYPES:
            norm_type = "social"

        clamped_importance = _clamp_int(importance, 1, 5, 2)

        with self._lock:
            entry = DiaryEntry(
                id=self._next_id,
                bot_guid=bot_key,
                peer_guid=peer_key,
                timestamp=ts,
                zone_name=clean_zone,
                mood=norm_mood,
                entry_type=norm_type,
                importance=clamped_importance,
                tags=clean_tags,
                title=clean_title,
                body=clean_body,
            )
            self._next_id += 1
            self._added_count += 1

            bucket = self._entries_by_bot.setdefault(bot_key, [])
            bucket.append(entry)

            while len(bucket) > self._max_entries_per_bot:
                evict_idx = min(
                    range(len(bucket)),
                    key=lambda idx: (bucket[idx].importance, bucket[idx].timestamp, bucket[idx].id),
                )
                bucket.pop(evict_idx)
                self._pruned_count += 1

            return entry

    def get_entries(
        self,
        bot_guid: int,
        *,
        peer_guid: int = 0,
        type_filter: str = "all",
        limit: int = 24,
    ) -> List[DiaryEntry]:
        """Return newest-first entries for `(bot_guid, peer_guid)` with strict isolation."""
        bot_key = int(bot_guid)
        peer_key = int(peer_guid)
        norm_filter = _strip_control_chars(type_filter).lower() or "all"
        max_items = max(0, int(limit))
        if max_items == 0:
            return []

        with self._lock:
            bucket = self._entries_by_bot.get(bot_key)
            if not bucket:
                return []

            matched = [
                entry
                for entry in bucket
                if entry.peer_guid == peer_key
                and (norm_filter == "all" or entry.entry_type == norm_filter)
            ]
            matched.sort(key=lambda e: (e.timestamp, e.id), reverse=True)
            return matched[:max_items]

    def condense_lines(
        self,
        bot_guid: int,
        raw_lines: Iterable[str],
        *,
        zone_name: str = "",
        peer_guid: int = 0,
        now_ts: Optional[float] = None,
    ) -> Optional[DiaryEntry]:
        """Deterministically summarize raw event lines into one `condensed` entry."""
        cleaned_lines: List[str] = []
        seen = set()
        for line in raw_lines:
            clean = _strip_control_chars(line)
            if not clean:
                continue
            key = clean.lower()
            if key in seen:
                continue
            seen.add(key)
            cleaned_lines.append(clean)

        if not cleaned_lines:
            return None

        clean_zone = _strip_control_chars(zone_name)[:_MAX_ZONE_LEN]
        count = len(cleaned_lines)
        title = (
            f"Summary ({clean_zone}, {count} events)"
            if clean_zone
            else f"Summary ({count} events)"
        )[:_MAX_TITLE_LEN]

        # Deterministic, zero-cost join within the body limit.
        parts: List[str] = []
        used = 0
        for line in cleaned_lines:
            addition = line if not parts else f"; {line}"
            if used + len(addition) > _MAX_BODY_LEN:
                remaining = _MAX_BODY_LEN - used
                if not parts and remaining > 3:
                    parts.append(line[: remaining - 3] + "...")
                break
            parts.append(line)
            used += len(addition)
        body = "; ".join(parts)

        # Infer mood from combined text keywords deterministically.
        combined = " ".join(cleaned_lines).lower()
        mood = "neutral"
        for keyword in (
            "wipe",
            "boss_kill",
            "near_wipe",
            "dungeon_run",
            "quest_arc",
            "logout_reflection",
            "social",
        ):
            if keyword.replace("_", " ") in combined or keyword in combined:
                mood = self.infer_mood(keyword)
                break

        importance = 3 if count >= 4 else 2
        with self._lock:
            entry = self.add_entry(
                bot_guid,
                peer_guid=peer_guid,
                zone_name=clean_zone,
                mood=mood,
                entry_type="condensed",
                importance=importance,
                tags="condensed",
                title=title,
                body=body,
                now_ts=now_ts,
            )
            self._condensed_count += 1
            return entry

    def build_prompt_context(
        self,
        bot_guid: int,
        *,
        peer_guid: int = 0,
        max_chars: int = 480,
    ) -> str:
        """Build a compact diary context string strictly scoped to `(bot_guid, peer_guid)`."""
        budget = max(0, int(max_chars))
        if budget == 0:
            return ""

        entries = self.get_entries(bot_guid, peer_guid=peer_guid, type_filter="all", limit=12)
        if not entries:
            return ""

        lines: List[str] = []
        used = 0
        for entry in entries:
            prefix = f"[{entry.entry_type}/{entry.mood}"
            if entry.zone_name:
                prefix += f"@{entry.zone_name}"
            prefix += "]"
            label = f"{entry.title}: {entry.body}" if entry.title else entry.body
            line = f"- {prefix} {label}".strip()
            cost = len(line) + (1 if lines else 0)
            if used + cost > budget:
                if not lines and budget > 3:
                    lines.append(line[: budget - 3] + "...")
                break
            lines.append(line)
            used += cost

        return "\n".join(lines)

    @staticmethod
    def infer_mood(outcome_type: str) -> str:
        """Deterministically infer a valid diary mood from an outcome type string."""
        key = _strip_control_chars(outcome_type).lower().replace("-", "_").replace(" ", "_")
        return _MOOD_BY_OUTCOME.get(key, "neutral")

    def stats(self) -> Dict[str, int]:
        """Return aggregate diary counters and occupancy."""
        with self._lock:
            total_entries = sum(len(bucket) for bucket in self._entries_by_bot.values())
            return {
                "bots": len(self._entries_by_bot),
                "total_entries": total_entries,
                "max_entries_per_bot": self._max_entries_per_bot,
                "added_count": self._added_count,
                "condensed_count": self._condensed_count,
                "pruned_count": self._pruned_count,
            }


class HourlyQuotaTracker:
    """Thread-safe sliding 1-hour quota tracker (`0` = unlimited)."""

    def __init__(self, per_bot_hourly: int = 30, per_player_hourly: int = 60) -> None:
        self._lock = threading.RLock()
        self._per_bot_hourly = max(0, int(per_bot_hourly))
        self._per_player_hourly = max(0, int(per_player_hourly))
        self._bot_events: Dict[int, Deque[float]] = {}
        self._player_events: Dict[int, Deque[float]] = {}

    @staticmethod
    def _prune(bucket: Deque[float], now: float) -> None:
        cutoff = now - _HOUR_SECONDS
        while bucket and bucket[0] <= cutoff:
            bucket.popleft()

    def try_consume(
        self,
        bot_guid: int,
        player_guid: int = 0,
        now_ts: Optional[float] = None,
    ) -> Tuple[bool, str]:
        """Attempt to consume 1 quota unit. Returns `(allowed, reason)`."""
        bot_key = int(bot_guid)
        player_key = int(player_guid)
        now = time.time() if now_ts is None else float(now_ts)

        with self._lock:
            bot_bucket = self._bot_events.setdefault(bot_key, deque())
            self._prune(bot_bucket, now)
            if self._per_bot_hourly > 0 and len(bot_bucket) >= self._per_bot_hourly:
                return False, "bot_hourly_quota_exceeded"

            player_bucket: Optional[Deque[float]] = None
            if player_key != 0 and self._per_player_hourly > 0:
                player_bucket = self._player_events.setdefault(player_key, deque())
                self._prune(player_bucket, now)
                if len(player_bucket) >= self._per_player_hourly:
                    return False, "player_hourly_quota_exceeded"
            elif player_key != 0:
                player_bucket = self._player_events.setdefault(player_key, deque())
                self._prune(player_bucket, now)

            bot_bucket.append(now)
            if player_bucket is not None:
                player_bucket.append(now)
            return True, "ok"

    def usage(
        self,
        bot_guid: int,
        player_guid: int = 0,
        now_ts: Optional[float] = None,
    ) -> Dict[str, Any]:
        """Return current sliding-hour usage snapshot for bot and optional player."""
        bot_key = int(bot_guid)
        player_key = int(player_guid)
        now = time.time() if now_ts is None else float(now_ts)

        with self._lock:
            bot_bucket = self._bot_events.get(bot_key)
            if bot_bucket is not None:
                self._prune(bot_bucket, now)
            bot_used = len(bot_bucket) if bot_bucket else 0

            player_used = 0
            if player_key != 0:
                player_bucket = self._player_events.get(player_key)
                if player_bucket is not None:
                    self._prune(player_bucket, now)
                player_used = len(player_bucket) if player_bucket else 0

            return {
                "bot_guid": bot_key,
                "bot_used": bot_used,
                "bot_limit": self._per_bot_hourly,
                "player_guid": player_key,
                "player_used": player_used,
                "player_limit": self._per_player_hourly,
            }


class VoiceBridgeHook:
    """Thread-safe proximity voice hook that strictly blocks private/whisper traffic."""

    def __init__(
        self,
        enabled: bool = False,
        callback: Optional[Callable[[Dict[str, Any]], Any]] = None,
    ) -> None:
        self._lock = threading.RLock()
        self._enabled = bool(enabled)
        self._callback = callback
        self._emitted_count = 0
        self._blocked_disabled = 0
        self._blocked_private = 0
        self._blocked_empty = 0
        self._error_count = 0

    def emit(
        self,
        bot_guid: int,
        text: str,
        *,
        audience: str = "public",
        channel: int = 0,
        now_ts: Optional[float] = None,
    ) -> bool:
        """Emit public speech to the voice bridge callback; never leaks private/whisper."""
        norm_audience = _strip_control_chars(audience).lower()
        clean_text = _strip_control_chars(text)
        ts = time.time() if now_ts is None else float(now_ts)

        with self._lock:
            if not self._enabled:
                self._blocked_disabled += 1
                return False
            if norm_audience in _PRIVATE_AUDIENCES:
                self._blocked_private += 1
                return False
            if not clean_text:
                self._blocked_empty += 1
                return False
            cb = self._callback

        if cb is not None:
            payload: Dict[str, Any] = {
                "bot_guid": int(bot_guid),
                "text": clean_text,
                "audience": norm_audience or "public",
                "channel": int(channel),
                "timestamp": ts,
            }
            try:
                cb(payload)
            except Exception:
                with self._lock:
                    self._error_count += 1
                return False

        with self._lock:
            self._emitted_count += 1
        return True

    def stats(self) -> Dict[str, Any]:
        """Return hook emission and suppression counters."""
        with self._lock:
            return {
                "enabled": self._enabled,
                "emitted_count": self._emitted_count,
                "blocked_disabled": self._blocked_disabled,
                "blocked_private": self._blocked_private,
                "blocked_empty": self._blocked_empty,
                "error_count": self._error_count,
            }


__all__ = [
    "DIARY_MOODS",
    "DIARY_TYPES",
    "DiaryEntry",
    "CompanionDiary",
    "HourlyQuotaTracker",
    "VoiceBridgeHook",
]
