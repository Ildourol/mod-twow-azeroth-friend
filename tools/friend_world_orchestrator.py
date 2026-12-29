#!/usr/bin/env python3
"""friend_world_orchestrator.py - Thread-safe V3 world orchestration primitives.

Pure Python 3 standard library module providing:
- FeatureFlagRegistry: 13 pre-seeded runtime feature flags.
- DemoAcceptanceGates: 5 acceptance gates with sanitized notes.
- AiMmoEventLog: bounded privacy-safe ring buffer for operational events.
- WorldOrchestrator: BG slot cap, dungeon/raid quota calculation, and
  orphan dungeon occupant reaper.
"""

from collections import deque
from dataclasses import dataclass
import re
import threading
import time
from typing import Any, Deque, Dict, List, Optional, Set, Tuple

DEFAULT_FEATURE_FLAGS: Dict[str, bool] = {
    "enable": False,
    "local_drive": True,
    "drive_arbitration": False,
    "emergent_twinks": False,
    "chat_guard": True,
    "overnight_chat": False,
    "strict_whisper_privacy": True,
    "ewma_market": True,
    "budget_fail_closed": True,
    "orphan_reaper": True,
    "bg_cap": True,
    "raid_scaling": True,
    "auto_fallback": True,
    "allow_ownerless_autonomy": False,
}

GATE_NAMES: Tuple[str, ...] = (
    "cross_session_memory",
    "observation_callback",
    "natural_language_group",
    "lfg_dungeon_run",
    "opposite_personas",
)

GATE_STATUSES: Tuple[str, ...] = ("pending", "passed", "failed")

EVENT_CATEGORIES: Tuple[str, ...] = (
    "decision",
    "fallback",
    "chat",
    "budget",
    "market",
    "system",
)

_CONTROL_CHAR_RE = re.compile(r"[\x00-\x1f\x7f]+")
_WHITESPACE_RE = re.compile(r"\s+")
_SECRET_PATTERNS: Tuple[Tuple[re.Pattern[str], str], ...] = (
    (re.compile(r"(?i)\bbearer\s+[A-Za-z0-9._\-]+"), "Bearer [REDACTED]"),
    (re.compile(r"\bsk-[A-Za-z0-9_\-]{8,}"), "[REDACTED_KEY]"),
    (re.compile(r"(?i)\b(api[_-]?key|token|password|secret)\s*[:=]\s*\S+"), r"\1=[REDACTED]"),
)


def _sanitize_text(text: Any, max_len: int) -> str:
    raw = "" if text is None else str(text)
    cleaned = _CONTROL_CHAR_RE.sub(" ", raw)
    cleaned = _WHITESPACE_RE.sub(" ", cleaned).strip()
    for pattern, repl in _SECRET_PATTERNS:
        cleaned = pattern.sub(repl, cleaned)
    if len(cleaned) > max_len:
        cleaned = cleaned[:max_len]
    return cleaned


class FeatureFlagRegistry:
    """Thread-safe registry of V3 runtime feature flags."""

    def __init__(self, initial: Optional[Dict[str, bool]] = None) -> None:
        self._lock = threading.RLock()
        self._flags: Dict[str, bool] = dict(DEFAULT_FEATURE_FLAGS)
        if initial:
            for k, v in initial.items():
                self._flags[str(k)] = bool(v)

    def get(self, name: str, default: bool = False) -> bool:
        with self._lock:
            if name in self._flags:
                return self._flags[name]
            return bool(default)

    def set(self, name: str, value: Any) -> bool:
        key = str(name)
        val = bool(value)
        with self._lock:
            self._flags[key] = val
            return val

    def snapshot(self) -> Dict[str, bool]:
        with self._lock:
            return dict(self._flags)


class DemoAcceptanceGates:
    """Thread-safe tracker for the 5 V3 demo acceptance gates."""

    MAX_NOTE_LEN = 120

    def __init__(self) -> None:
        self._lock = threading.RLock()
        self._gates: Dict[str, Dict[str, Any]] = {
            name: {"status": "pending", "note": "", "updated_ts": None}
            for name in GATE_NAMES
        }

    def set_gate(
        self,
        name: str,
        status: str,
        note: str = "",
        now_ts: Optional[float] = None,
    ) -> Dict[str, Any]:
        gate_name = str(name).strip()
        gate_status = str(status).strip().lower()
        if gate_name not in GATE_NAMES:
            raise ValueError(f"Unknown gate name: {gate_name!r}")
        if gate_status not in GATE_STATUSES:
            raise ValueError(
                f"Invalid gate status {gate_status!r}; expected one of {GATE_STATUSES}"
            )
        ts = time.time() if now_ts is None else float(now_ts)
        sanitized_note = _sanitize_text(note, self.MAX_NOTE_LEN)
        with self._lock:
            entry = {
                "status": gate_status,
                "note": sanitized_note,
                "updated_ts": ts,
            }
            self._gates[gate_name] = entry
            return dict(entry)

    def snapshot(self) -> Dict[str, Dict[str, Any]]:
        with self._lock:
            return {name: dict(entry) for name, entry in self._gates.items()}


class AiMmoEventLog:
    """Bounded, thread-safe, privacy-safe ring buffer for V3 events."""

    MAX_MESSAGE_LEN = 240

    def __init__(self, capacity: int = 100) -> None:
        cap = int(capacity)
        if cap < 1:
            raise ValueError("capacity must be >= 1")
        self._lock = threading.RLock()
        self._capacity = cap
        self._seq = 0
        self._events: Deque[Dict[str, Any]] = deque(maxlen=cap)

    def push(
        self,
        category: str,
        message: str,
        now_ts: Optional[float] = None,
    ) -> Dict[str, Any]:
        cat = str(category).strip().lower()
        if cat not in EVENT_CATEGORIES:
            raise ValueError(
                f"Invalid event category {cat!r}; expected one of {EVENT_CATEGORIES}"
            )
        ts = time.time() if now_ts is None else float(now_ts)
        sanitized_msg = _sanitize_text(message, self.MAX_MESSAGE_LEN)
        with self._lock:
            self._seq += 1
            entry: Dict[str, Any] = {
                "seq": self._seq,
                "ts": ts,
                "category": cat,
                "message": sanitized_msg,
            }
            self._events.append(entry)
            return dict(entry)

    def query(self, category: str = "all", limit: int = 50) -> List[Dict[str, Any]]:
        cat = str(category).strip().lower()
        if cat != "all" and cat not in EVENT_CATEGORIES:
            raise ValueError(
                f"Invalid event category {cat!r}; expected 'all' or one of {EVENT_CATEGORIES}"
            )
        max_items = max(0, int(limit))
        if max_items == 0:
            return []
        with self._lock:
            if cat == "all":
                matched = list(self._events)
            else:
                matched = [e for e in self._events if e["category"] == cat]
            return [dict(e) for e in matched[-max_items:]]

    def clear(self) -> None:
        with self._lock:
            self._events.clear()

    def snapshot(self) -> Dict[str, Any]:
        with self._lock:
            return {
                "capacity": self._capacity,
                "count": len(self._events),
                "events": [dict(e) for e in self._events],
            }


@dataclass
class _DungeonOccupant:
    bot_guid: int
    map_id: int
    instance_id: int
    is_dead: bool
    in_combat: bool
    in_managed_run: bool
    orphan_since: Optional[float]
    last_seen: float


class WorldOrchestrator:
    """Thread-safe coordinator for BG caps, group quotas, and dungeon orphan reaping."""

    def __init__(
        self,
        max_active_bg_bots: int = 60,
        max_raid_size: int = 20,
        reaper_interval_s: float = 30.0,
        alive_timeout_s: float = 90.0,
        dead_timeout_s: float = 180.0,
        batch_size: int = 24,
    ) -> None:
        self._lock = threading.RLock()
        self.max_active_bg_bots = max(0, int(max_active_bg_bots))
        self.max_raid_size = max(1, int(max_raid_size))
        self.reaper_interval_s = max(0.0, float(reaper_interval_s))
        self.alive_timeout_s = max(0.0, float(alive_timeout_s))
        self.dead_timeout_s = max(0.0, float(dead_timeout_s))
        self.batch_size = max(1, int(batch_size))

        self._active_bg_bots: Set[int] = set()
        self._occupants: Dict[int, _DungeonOccupant] = {}
        self._last_reap_ts: Optional[float] = None

    def try_reserve_bg_slot(self, bot_guid: int) -> bool:
        guid = int(bot_guid)
        with self._lock:
            if guid in self._active_bg_bots:
                return True
            if len(self._active_bg_bots) >= self.max_active_bg_bots:
                return False
            self._active_bg_bots.add(guid)
            return True

    def release_bg_slot(self, bot_guid: int) -> bool:
        guid = int(bot_guid)
        with self._lock:
            if guid in self._active_bg_bots:
                self._active_bg_bots.remove(guid)
                return True
            return False

    def active_bg_count(self) -> int:
        with self._lock:
            return len(self._active_bg_bots)

    def compute_group_quota(
        self,
        is_raid: bool,
        max_raid_size: Optional[int] = None,
    ) -> Dict[str, int]:
        if not is_raid:
            return {"target_size": 5, "tanks": 1, "healers": 1, "dps": 3}
        raw_size = self.max_raid_size if max_raid_size is None else int(max_raid_size)
        target_size = max(1, raw_size)
        if target_size < 10:
            tanks = 1
        else:
            tanks = max(2, min(target_size, target_size // 10))
        remaining = max(0, target_size - tanks)
        if remaining == 0:
            healers = 0
        else:
            healers = max(1, min(remaining, target_size // 5))
        dps = max(0, target_size - tanks - healers)
        return {
            "target_size": target_size,
            "tanks": tanks,
            "healers": healers,
            "dps": dps,
        }

    def track_dungeon_occupant(
        self,
        bot_guid: int,
        map_id: int,
        instance_id: int,
        *,
        is_dead: bool = False,
        in_combat: bool = False,
        in_managed_run: bool = False,
        now: Optional[float] = None,
    ) -> None:
        guid = int(bot_guid)
        mid = int(map_id)
        iid = int(instance_id)
        ts = time.time() if now is None else float(now)
        dead = bool(is_dead)
        combat = bool(in_combat)
        managed = bool(in_managed_run)

        with self._lock:
            existing = self._occupants.get(guid)
            if combat or managed:
                orphan_since: Optional[float] = None
            elif (
                existing is not None
                and existing.map_id == mid
                and existing.instance_id == iid
                and existing.is_dead == dead
                and existing.orphan_since is not None
            ):
                orphan_since = existing.orphan_since
            else:
                orphan_since = ts

            self._occupants[guid] = _DungeonOccupant(
                bot_guid=guid,
                map_id=mid,
                instance_id=iid,
                is_dead=dead,
                in_combat=combat,
                in_managed_run=managed,
                orphan_since=orphan_since,
                last_seen=ts,
            )

    def remove_dungeon_occupant(self, bot_guid: int) -> bool:
        guid = int(bot_guid)
        with self._lock:
            return self._occupants.pop(guid, None) is not None

    def collect_orphans_to_evacuate(self, now: Optional[float] = None) -> List[int]:
        ts = time.time() if now is None else float(now)
        with self._lock:
            if (
                self._last_reap_ts is not None
                and (ts - self._last_reap_ts) < self.reaper_interval_s
            ):
                return []
            self._last_reap_ts = ts

            candidates: List[Tuple[float, int]] = []
            for occ in self._occupants.values():
                if occ.in_combat or occ.in_managed_run or occ.orphan_since is None:
                    continue
                timeout = self.dead_timeout_s if occ.is_dead else self.alive_timeout_s
                if (ts - occ.orphan_since) >= timeout:
                    candidates.append((occ.orphan_since, occ.bot_guid))

            candidates.sort()
            evacuate = [guid for _, guid in candidates[: self.batch_size]]
            for guid in evacuate:
                self._occupants.pop(guid, None)
            return evacuate
