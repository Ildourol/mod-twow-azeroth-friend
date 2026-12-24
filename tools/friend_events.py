"""Bounded, cursor-paged in-memory event log for AzerothFriend.

Adapted from turtle-agent's internal/events/log.go:
- Monotonic sequence numbers starting at 1
- Bounded ring capacity (drops oldest 10% when full)
- Cursor-paged queries returning {events, next, oldest, dropped, more}
"""

import threading
import time
from typing import Any, Dict, Iterable, List, Optional, Sequence

DEFAULT_CAPACITY = 500
DEFAULT_LIMIT = 500
MAX_LIMIT = 5000


class EventLog:
    """Thread-safe bounded ring buffer of structured companion/bridge events."""

    def __init__(self, capacity: int = DEFAULT_CAPACITY) -> None:
        self.capacity = max(10, int(capacity))
        self._lock = threading.Lock()
        self._buf: List[Dict[str, Any]] = []
        self._last_seq: int = 0
        self._base_mono: float = time.monotonic()

    def append(
        self,
        kind: str,
        *,
        bot_guid: int = 0,
        source: str = "",
        target: str = "",
        text: str = "",
        data: Optional[Dict[str, Any]] = None,
        now_wall: Optional[float] = None,
    ) -> Dict[str, Any]:
        """Append one event, assign monotonic seq, and evict oldest 10% if full."""
        wall = time.time() if now_wall is None else float(now_wall)
        mono_ms = max(0, int((time.monotonic() - self._base_mono) * 1000))
        entry: Dict[str, Any] = {
            "seq": 0,
            "ts": int(wall),
            "mono_ms": mono_ms,
            "kind": str(kind or "unknown"),
        }
        if bot_guid:
            entry["bot_guid"] = int(bot_guid)
        if source:
            entry["source"] = str(source)
        if target:
            entry["target"] = str(target)
        if text:
            entry["text"] = str(text)
        if data:
            entry["data"] = dict(data)

        with self._lock:
            self._last_seq += 1
            entry["seq"] = self._last_seq
            if len(self._buf) >= self.capacity:
                drop_count = max(1, self.capacity // 10)
                del self._buf[:drop_count]
            self._buf.append(entry)
            return dict(entry)

    def last_seq(self) -> int:
        with self._lock:
            return self._last_seq

    def read(
        self,
        *,
        since: int = 0,
        kinds: Optional[Sequence[str]] = None,
        bot_guid: Optional[int] = None,
        limit: int = DEFAULT_LIMIT,
    ) -> Dict[str, Any]:
        """Return a cursor-paged slice of events strictly after ``since``."""
        since_seq = max(0, int(since or 0))
        page_limit = int(limit or DEFAULT_LIMIT)
        if page_limit <= 0:
            page_limit = DEFAULT_LIMIT
        if page_limit > MAX_LIMIT:
            page_limit = MAX_LIMIT

        kind_filter = {str(k).strip() for k in (kinds or []) if str(k).strip()}
        guid_filter = int(bot_guid) if bot_guid is not None and int(bot_guid) > 0 else None

        with self._lock:
            oldest = self._buf[0]["seq"] if self._buf else (self._last_seq + 1)
            if since_seq > self._last_seq:
                return {
                    "events": [],
                    "next": self._last_seq,
                    "oldest": oldest,
                    "dropped": False,
                    "more": False,
                }

            dropped = (since_seq + 1) < oldest
            events: List[Dict[str, Any]] = []
            next_seq = since_seq
            more = False

            # Binary search for first entry with seq > since_seq
            lo, hi = 0, len(self._buf)
            while lo < hi:
                mid = (lo + hi) // 2
                if self._buf[mid]["seq"] > since_seq:
                    hi = mid
                else:
                    lo = mid + 1

            for idx in range(lo, len(self._buf)):
                if len(events) >= page_limit:
                    more = True
                    break
                ev = self._buf[idx]
                next_seq = ev["seq"]
                if kind_filter and ev.get("kind") not in kind_filter:
                    continue
                if guid_filter is not None and int(ev.get("bot_guid") or 0) != guid_filter:
                    continue
                events.append(dict(ev))

            return {
                "events": events,
                "next": next_seq,
                "oldest": oldest,
                "dropped": dropped,
                "more": more,
            }

    def forget_bot(self, bot_guid: int) -> None:
        guid = int(bot_guid)
        with self._lock:
            self._buf = [ev for ev in self._buf if int(ev.get("bot_guid") or 0) != guid]

    def clear(self) -> None:
        with self._lock:
            self._buf.clear()
