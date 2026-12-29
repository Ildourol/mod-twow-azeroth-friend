"""Chat policy guard and strict audience memory filter for AzerothFriend.

Pure Python 3 stdlib module implementing:
- normalize_speech_hash(text): stable 16-char SHA-256 prefix for deduplication
- is_native_ready_check_noise(text): detects [Hp]xN / [Food]xN / [Water]xN spam
- ChatPolicyGate: thread-safe outbound speech rate-limiter, overnight human gate,
  duplicate-hash TTL cache, synthetic echo suppression, and reply-chain guard
- AudienceMemoryFilter: strict private/whisper memory isolation
"""

from __future__ import annotations

import hashlib
import re
import threading
import time
import unicodedata
from typing import Any, Dict, List, Optional, Tuple

_READY_CHECK_NOISE_RE = re.compile(r"\[(?:hp|food|water)\]\s*x\s*\d+", re.IGNORECASE)
_WHITESPACE_RE = re.compile(r"\s+")

_DIRECTED_CHANNELS = frozenset({"whisper", "directed", "directed_say"})
_PRIVATE_AUDIENCES = frozenset({"private", "whisper"})


def _strip_control_chars(text: str) -> str:
    return "".join(ch for ch in text if unicodedata.category(ch) != "Cc")


def normalize_speech_hash(text: str) -> str:
    """Normalize speech text and return a 16-character SHA-256 hex prefix.

    Strips control characters, collapses whitespace runs to a single space,
    trims ends, and lowercases before hashing.
    """
    cleaned = _strip_control_chars(text or "")
    collapsed = _WHITESPACE_RE.sub(" ", cleaned).strip().lower()
    return hashlib.sha256(collapsed.encode("utf-8", errors="replace")).hexdigest()[:16]


def is_native_ready_check_noise(text: str) -> bool:
    """Return True when text contains native ready-check spam such as [Hp]xN, [Food]xN, [Water]xN."""
    if not text:
        return False
    return bool(_READY_CHECK_NOISE_RE.search(text))


class ChatPolicyGate:
    """Thread-safe outbound chat policy gate for bot speech."""

    def __init__(
        self,
        *,
        global_cooldown_s: float = 22.0,
        zone_cooldown_s: float = 20.0,
        bot_public_cooldown_s: float = 300.0,
        bot_reply_cooldown_s: float = 40.0,
        directed_say_cooldown_s: float = 8.0,
        duplicate_ttl_s: float = 300.0,
        synthetic_echo_ttl_s: float = 3.0,
        max_reply_chain_depth: int = 2,
        overnight_start_hour: int = 1,
        overnight_end_hour: int = 7,
    ) -> None:
        self.global_cooldown_s = float(global_cooldown_s)
        self.zone_cooldown_s = float(zone_cooldown_s)
        self.bot_public_cooldown_s = float(bot_public_cooldown_s)
        self.bot_reply_cooldown_s = float(bot_reply_cooldown_s)
        self.directed_say_cooldown_s = float(directed_say_cooldown_s)
        self.duplicate_ttl_s = float(duplicate_ttl_s)
        self.synthetic_echo_ttl_s = float(synthetic_echo_ttl_s)
        self.max_reply_chain_depth = int(max_reply_chain_depth)
        self.overnight_start_hour = int(overnight_start_hour) % 24
        self.overnight_end_hour = int(overnight_end_hour) % 24

        self._lock = threading.Lock()
        self._last_global: Optional[float] = None
        self._last_zone: Dict[int, float] = {}
        self._last_bot_public: Dict[int, float] = {}
        self._last_bot_reply: Dict[int, float] = {}
        self._last_directed_say: Dict[int, float] = {}
        self._dup_hashes: Dict[str, float] = {}
        self._synthetic_echo: Dict[Tuple[int, str], float] = {}

        self._allowed_count = 0
        self._blocked_count = 0
        self._blocked_reasons: Dict[str, int] = {}

    def _now(self, now: Optional[float]) -> float:
        return time.time() if now is None else float(now)

    def _is_overnight_hour(self, ts: float) -> bool:
        hour = time.localtime(ts).tm_hour
        start = self.overnight_start_hour
        end = self.overnight_end_hour
        if start == end:
            return False
        if start < end:
            return start <= hour < end
        return hour >= start or hour < end

    def _prune_locked(self, ts: float) -> None:
        dup_cutoff = ts - self.duplicate_ttl_s
        if self._dup_hashes:
            stale = [h for h, seen in self._dup_hashes.items() if seen <= dup_cutoff]
            for h in stale:
                del self._dup_hashes[h]

        echo_cutoff = ts - self.synthetic_echo_ttl_s
        if self._synthetic_echo:
            stale_echo = [k for k, seen in self._synthetic_echo.items() if seen <= echo_cutoff]
            for k in stale_echo:
                del self._synthetic_echo[k]

    def _deny_locked(self, reason: str) -> Tuple[bool, str]:
        self._blocked_count += 1
        self._blocked_reasons[reason] = self._blocked_reasons.get(reason, 0) + 1
        return False, reason

    def allow_outbound(
        self,
        bot_guid: int,
        zone_id: int,
        text: str,
        *,
        channel: str = "party",
        humans_online: int = 1,
        parent_depth: int = 0,
        now: Optional[float] = None,
    ) -> Tuple[bool, str]:
        """Check whether an outbound bot utterance is allowed under current policy."""
        ts = self._now(now)
        norm_channel = (channel or "party").strip().lower()
        is_directed = norm_channel in _DIRECTED_CHANNELS
        is_reply = int(parent_depth) > 0

        with self._lock:
            self._prune_locked(ts)

            if not text or not _strip_control_chars(text).strip():
                return self._deny_locked("empty_text")

            if is_native_ready_check_noise(text):
                return self._deny_locked("ready_check_noise")

            if int(parent_depth) >= self.max_reply_chain_depth:
                return self._deny_locked("max_reply_chain_depth")

            if int(humans_online) <= 0 and self._is_overnight_hour(ts):
                return self._deny_locked("overnight_no_humans")

            speech_hash = normalize_speech_hash(text)
            last_dup = self._dup_hashes.get(speech_hash)
            if last_dup is not None and (ts - last_dup) < self.duplicate_ttl_s:
                return self._deny_locked("duplicate_speech")

            if is_directed:
                last_dir = self._last_directed_say.get(bot_guid)
                if last_dir is not None and (ts - last_dir) < self.directed_say_cooldown_s:
                    return self._deny_locked("directed_say_cooldown")
            else:
                if self._last_global is not None and (ts - self._last_global) < self.global_cooldown_s:
                    return self._deny_locked("global_cooldown")

                last_zone = self._last_zone.get(zone_id)
                if last_zone is not None and (ts - last_zone) < self.zone_cooldown_s:
                    return self._deny_locked("zone_cooldown")

                if is_reply:
                    last_reply = self._last_bot_reply.get(bot_guid)
                    if last_reply is not None and (ts - last_reply) < self.bot_reply_cooldown_s:
                        return self._deny_locked("bot_reply_cooldown")
                else:
                    last_pub = self._last_bot_public.get(bot_guid)
                    if last_pub is not None and (ts - last_pub) < self.bot_public_cooldown_s:
                        return self._deny_locked("bot_public_cooldown")

            self._allowed_count += 1
            return True, "ok"

    def record_outbound(
        self,
        bot_guid: int,
        zone_id: int,
        text: str,
        *,
        channel: str = "party",
        parent_depth: int = 0,
        now: Optional[float] = None,
    ) -> None:
        """Record a sent outbound utterance so cooldown and duplicate caches stay updated."""
        ts = self._now(now)
        norm_channel = (channel or "party").strip().lower()
        is_directed = norm_channel in _DIRECTED_CHANNELS
        is_reply = int(parent_depth) > 0
        speech_hash = normalize_speech_hash(text)

        with self._lock:
            self._prune_locked(ts)
            self._dup_hashes[speech_hash] = ts
            if is_directed:
                self._last_directed_say[bot_guid] = ts
            else:
                self._last_global = ts
                self._last_zone[zone_id] = ts
                if is_reply:
                    self._last_bot_reply[bot_guid] = ts
                else:
                    self._last_bot_public[bot_guid] = ts

    def mark_synthetic_say(self, bot_guid: int, text: str, now: Optional[float] = None) -> None:
        """Mark an utterance as synthetic so its echo can be suppressed within the TTL window."""
        ts = self._now(now)
        key = (bot_guid, normalize_speech_hash(text))
        with self._lock:
            self._prune_locked(ts)
            self._synthetic_echo[key] = ts

    def consume_synthetic_say(self, bot_guid: int, text: str, now: Optional[float] = None) -> bool:
        """Consume a matching synthetic say entry within TTL; return True if suppressed."""
        ts = self._now(now)
        key = (bot_guid, normalize_speech_hash(text))
        with self._lock:
            self._prune_locked(ts)
            seen = self._synthetic_echo.pop(key, None)
            if seen is None:
                return False
            return (ts - seen) <= self.synthetic_echo_ttl_s

    def snapshot(self) -> Dict[str, Any]:
        """Return a thread-safe snapshot of current policy state and counters."""
        with self._lock:
            return {
                "cooldowns_s": {
                    "global": self.global_cooldown_s,
                    "zone": self.zone_cooldown_s,
                    "bot_public": self.bot_public_cooldown_s,
                    "bot_reply": self.bot_reply_cooldown_s,
                    "directed_say": self.directed_say_cooldown_s,
                    "duplicate_ttl": self.duplicate_ttl_s,
                    "synthetic_echo_ttl": self.synthetic_echo_ttl_s,
                },
                "max_reply_chain_depth": self.max_reply_chain_depth,
                "overnight_window_hours": [self.overnight_start_hour, self.overnight_end_hour],
                "last_global": self._last_global,
                "tracked_zones": len(self._last_zone),
                "tracked_bots_public": len(self._last_bot_public),
                "tracked_bots_reply": len(self._last_bot_reply),
                "tracked_bots_directed": len(self._last_directed_say),
                "duplicate_cache_size": len(self._dup_hashes),
                "synthetic_echo_cache_size": len(self._synthetic_echo),
                "allowed_count": self._allowed_count,
                "blocked_count": self._blocked_count,
                "blocked_reasons": dict(self._blocked_reasons),
            }


class AudienceMemoryFilter:
    """Strict privacy filter ensuring private/whisper memories never leak to public contexts."""

    def filter_entries(
        self,
        entries: List[Dict[str, Any]],
        *,
        target_audience: str = "public",
        peer_guid: int = 0,
    ) -> List[Dict[str, Any]]:
        norm_target = (target_audience or "public").strip().lower()
        target_peer = int(peer_guid or 0)
        allow_private = norm_target in _PRIVATE_AUDIENCES and target_peer != 0

        filtered: List[Dict[str, Any]] = []
        for entry in entries:
            if not isinstance(entry, dict):
                continue
            entry_audience = str(entry.get("audience", "public")).strip().lower()
            if entry_audience in _PRIVATE_AUDIENCES:
                if not allow_private:
                    continue
                entry_peer = int(entry.get("peer_guid", 0) or 0)
                if entry_peer != target_peer:
                    continue
            filtered.append(entry)
        return filtered
