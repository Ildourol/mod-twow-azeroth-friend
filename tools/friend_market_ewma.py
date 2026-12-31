"""EWMA market bias tracker and hourly activity rollup for AzerothFriend.

Pure Python 3 stdlib module implementing:
- EwmaMarketTracker: tracks player-only auction sales/expirations with EWMA pricing
  bias clamped to [-max_bias_pct, +max_bias_pct]. Explicitly ignores AHBot listings.
- HourlyActivityRollup: sliding hourly buckets for "Since You Left" summaries.
"""

from __future__ import annotations

import math
import threading
import time
from typing import Any, Dict, List, Optional


class EwmaMarketTracker:
    """Thread-safe EWMA pricing bias tracker backed strictly by player auctions."""

    def __init__(
        self,
        alpha: float = 0.25,
        decay: float = 0.70,
        max_bias_pct: int = 28,
        stale_ttl_s: float = 86400.0,
        max_items: int = 5000,
        max_price_copper: int = 10_000_000,
        max_price_delta_pct: float = 100.0,
    ) -> None:
        if not (0.0 < alpha <= 1.0):
            raise ValueError("alpha must be in (0.0, 1.0]")
        if not (0.0 <= decay <= 1.0):
            raise ValueError("decay must be in [0.0, 1.0]")
        if max_bias_pct < 0:
            raise ValueError("max_bias_pct must be >= 0")
        if max_items < 1:
            raise ValueError("max_items must be >= 1")
        if max_price_copper < 0:
            raise ValueError("max_price_copper must be >= 0")
        if max_price_delta_pct < 0.0 or not math.isfinite(max_price_delta_pct):
            raise ValueError("max_price_delta_pct must be a finite number >= 0")

        self.alpha = float(alpha)
        self.decay_factor = float(decay)
        self.max_bias_pct = int(max_bias_pct)
        self.stale_ttl_s = max(0.0, float(stale_ttl_s))
        self.max_items = int(max_items)
        self.max_price_copper = float(max_price_copper)
        self.max_price_delta_pct = float(max_price_delta_pct)

        self._lock = threading.Lock()
        self._items: Dict[int, Dict[str, Any]] = {}
        self._player_sold = 0
        self._player_expired = 0
        self._ahbot_ignored = 0
        self._decay_runs = 0
        self._evicted_items = 0

    def _clamp(self, value: float) -> float:
        limit = float(self.max_bias_pct)
        return max(-limit, min(limit, value))

    def _evict_oldest_locked(self) -> None:
        if len(self._items) < self.max_items:
            return
        oldest_key = min(self._items, key=lambda k: self._items[k].get("last_seen_ts", 0.0))
        del self._items[oldest_key]
        self._evicted_items += 1

    def record_auction(
        self,
        item_entry: int,
        *,
        sold: bool,
        unit_price_copper: int = 0,
        stack_count: int = 1,
        seller_is_ahbot: bool = False,
        now_ts: Optional[float] = None,
    ) -> None:
        """Record an auction outcome. Listings from AHBot are explicitly ignored."""
        ts = time.time() if now_ts is None else float(now_ts)
        with self._lock:
            if seller_is_ahbot:
                self._ahbot_ignored += 1
                return

            key = int(item_entry)
            qty = max(1, int(stack_count or 1))
            raw_price = float(unit_price_copper or 0)
            if not math.isfinite(raw_price):
                raw_price = 0.0
            price = max(0.0, min(self.max_price_copper, raw_price))
            state = self._items.get(key)
            if state is None:
                self._evict_oldest_locked()
                state = {
                    "ewma_price": 0.0,
                    "last_price": 0.0,
                    "sold_count": 0,
                    "expired_count": 0,
                    "sold_units": 0,
                    "bias_pct": 0.0,
                    "last_seen_ts": ts,
                }
                self._items[key] = state
            else:
                state["last_seen_ts"] = ts

            if sold:
                self._player_sold += 1
                state["sold_count"] += 1
                state["sold_units"] += qty
                if price > 0.0:
                    prev_ewma = state["ewma_price"]
                    if prev_ewma <= 0.0:
                        state["ewma_price"] = price
                        price_delta_pct = 0.0
                    else:
                        state["ewma_price"] = (self.alpha * price) + ((1.0 - self.alpha) * prev_ewma)
                        raw_delta = ((price - prev_ewma) / prev_ewma) * 100.0
                        price_delta_pct = max(-self.max_price_delta_pct, min(self.max_price_delta_pct, raw_delta))
                    state["last_price"] = price
                    nudge = self.alpha * (8.0 + price_delta_pct * 0.25)
                else:
                    nudge = self.alpha * 8.0
                state["bias_pct"] = self._clamp(state["bias_pct"] + nudge)
            else:
                self._player_expired += 1
                state["expired_count"] += 1
                state["bias_pct"] = self._clamp(state["bias_pct"] - (self.alpha * 12.0))

    def pricing_bias_pct(self, item_entry: int, now_ts: Optional[float] = None) -> int:
        """Return integer pricing bias percentage clamped to [-max_bias_pct, +max_bias_pct]."""
        ts = time.time() if now_ts is None else float(now_ts)
        with self._lock:
            state = self._items.get(int(item_entry))
            if state is None:
                return 0
            if self.stale_ttl_s > 0.0 and (ts - state.get("last_seen_ts", 0.0)) > self.stale_ttl_s:
                return 0
            raw = int(round(state["bias_pct"]))
            return max(-self.max_bias_pct, min(self.max_bias_pct, raw))

    def decay(self, now_ts: Optional[float] = None) -> None:
        """Decay every tracked item's pricing bias toward zero and evict stale items."""
        ts = time.time() if now_ts is None else float(now_ts)
        with self._lock:
            self._decay_runs += 1
            stale_keys: List[int] = []
            for item_id, state in self._items.items():
                if self.stale_ttl_s > 0.0 and (ts - state.get("last_seen_ts", 0.0)) > self.stale_ttl_s:
                    stale_keys.append(item_id)
                else:
                    state["bias_pct"] = self._clamp(state["bias_pct"] * self.decay_factor)
            for item_id in stale_keys:
                del self._items[item_id]
                self._evicted_items += 1

    def telemetry(self) -> Dict[str, Any]:
        """Return thread-safe telemetry snapshot excluding AHBot activity from EWMA stats."""
        with self._lock:
            items_summary = {
                str(item_id): {
                    "ewma_price_copper": round(state["ewma_price"], 2),
                    "last_price_copper": round(state["last_price"], 2),
                    "sold_count": state["sold_count"],
                    "expired_count": state["expired_count"],
                    "sold_units": state["sold_units"],
                    "last_seen_ts": round(state.get("last_seen_ts", 0.0), 3),
                    "bias_pct": max(
                        -self.max_bias_pct,
                        min(self.max_bias_pct, int(round(state["bias_pct"]))),
                    ),
                }
                for item_id, state in self._items.items()
            }
            return {
                "alpha": self.alpha,
                "decay": self.decay_factor,
                "max_bias_pct": self.max_bias_pct,
                "stale_ttl_s": self.stale_ttl_s,
                "max_items": self.max_items,
                "max_price_copper": self.max_price_copper,
                "max_price_delta_pct": self.max_price_delta_pct,
                "player_sold": self._player_sold,
                "player_expired": self._player_expired,
                "ahbot_ignored": self._ahbot_ignored,
                "decay_runs": self._decay_runs,
                "evicted_items": self._evicted_items,
                "items_tracked": len(self._items),
                "items": items_summary,
            }


class HourlyActivityRollup:
    """Thread-safe sliding hourly bucket rollup for 'Since You Left' summaries."""

    def __init__(self, hours: int = 24) -> None:
        if hours < 1:
            raise ValueError("hours must be >= 1")
        self.hours = int(hours)
        self._lock = threading.Lock()
        self._buckets: Dict[int, Dict[str, int]] = {}

    def _hour_epoch(self, ts: float) -> int:
        return int(ts // 3600)

    def _prune_locked(self, current_hour: int) -> None:
        min_hour = current_hour - self.hours + 1
        stale = [h for h in self._buckets if h < min_hour]
        for h in stale:
            del self._buckets[h]

    def record(self, kind: str, now_ts: Optional[float] = None) -> None:
        """Record one activity event of the given kind in its hourly bucket."""
        ts = time.time() if now_ts is None else float(now_ts)
        event_kind = (kind or "unknown").strip() or "unknown"
        hour_key = self._hour_epoch(ts)

        with self._lock:
            self._prune_locked(hour_key)
            bucket = self._buckets.get(hour_key)
            if bucket is None:
                bucket = {}
                self._buckets[hour_key] = bucket
            bucket[event_kind] = bucket.get(event_kind, 0) + 1

    def summary(self, now_ts: Optional[float] = None) -> Dict[str, Any]:
        """Return 'Since You Left' hourly bucket breakdown and totals."""
        ts = time.time() if now_ts is None else float(now_ts)
        current_hour = self._hour_epoch(ts)
        min_hour = current_hour - self.hours + 1

        with self._lock:
            self._prune_locked(current_hour)
            totals: Dict[str, int] = {}
            total_events = 0
            buckets: List[Dict[str, Any]] = []

            for hour_key in sorted(self._buckets):
                counts = dict(self._buckets[hour_key])
                bucket_total = sum(counts.values())
                total_events += bucket_total
                for k, v in counts.items():
                    totals[k] = totals.get(k, 0) + v
                hour_start = hour_key * 3600
                iso_hour = time.strftime("%Y-%m-%dT%H:00:00Z", time.gmtime(hour_start))
                buckets.append(
                    {
                        "hour_epoch": hour_key,
                        "iso_hour": iso_hour,
                        "counts": counts,
                        "total": bucket_total,
                    }
                )

            return {
                "hours": self.hours,
                "window_start_ts": min_hour * 3600,
                "window_end_ts": (current_hour + 1) * 3600,
                "totals": totals,
                "total_events": total_events,
                "buckets": buckets,
            }
