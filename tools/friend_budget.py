"""Pure-stdlib token cost estimation and thread-safe daily budget ledger for AzerothFriend."""

from __future__ import annotations

import json
import logging
import math
import os
import tempfile
import threading
import uuid
from datetime import datetime, timezone
from typing import Any, Dict, Optional, Tuple, Union

logger = logging.getLogger("azeroth_friend.budget")

# Conservative USD prices per 1,000,000 tokens.
# Unknown models fall back to "default" so costs fail conservatively rather than silently being $0.
MODEL_PRICING_PER_1M: Dict[str, Dict[str, float]] = {
    # OpenAI standard & mini
    "gpt-4o": {"input": 5.00, "output": 15.00},
    "gpt-4o-mini": {"input": 0.30, "output": 1.20},
    "gpt-4.1": {"input": 3.00, "output": 12.00},
    "gpt-4.1-mini": {"input": 0.80, "output": 3.20},
    "gpt-4.1-nano": {"input": 0.20, "output": 0.80},
    # OpenAI reasoning models
    "o1": {"input": 15.00, "output": 60.00},
    "o1-mini": {"input": 3.00, "output": 12.00},
    "o3": {"input": 10.00, "output": 40.00},
    "o3-mini": {"input": 1.10, "output": 4.40},
    "o4-mini": {"input": 1.10, "output": 4.40},
    "gpt-5": {"input": 5.00, "output": 20.00},
    "gpt-5-mini": {"input": 1.00, "output": 4.00},
    # Anthropic / Google / DeepSeek common OpenRouter slugs
    "claude-sonnet-4": {"input": 3.00, "output": 15.00},
    "claude-3.5-sonnet": {"input": 3.00, "output": 15.00},
    "claude-3.5-haiku": {"input": 0.80, "output": 4.00},
    "gemini-2.5-pro": {"input": 2.50, "output": 10.00},
    "gemini-2.5-flash": {"input": 0.30, "output": 2.50},
    "deepseek-chat": {"input": 0.50, "output": 1.50},
    "deepseek-reasoner": {"input": 1.00, "output": 3.00},
    # Explicit local/self-hosted models
    "ollama": {"input": 0.00, "output": 0.00},
    "local": {"input": 0.00, "output": 0.00},
    # Conservative fallback for unrecognized models
    "default": {"input": 5.00, "output": 15.00},
}

_TOKENS_PER_MILLION = 1_000_000.0
_INTERACTIVE_PRIORITY = "interactive"


def _utc_day_str() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%d")


def _lookup_pricing(model: str) -> Dict[str, float]:
    normalized = (model or "").strip().lower()
    if not normalized:
        return MODEL_PRICING_PER_1M["default"]

    if normalized in MODEL_PRICING_PER_1M:
        return MODEL_PRICING_PER_1M[normalized]

    # Strip provider prefix such as "openai/gpt-4o-mini" or "anthropic/claude-3.5-sonnet"
    base = normalized.rsplit("/", 1)[-1]
    if base in MODEL_PRICING_PER_1M:
        return MODEL_PRICING_PER_1M[base]

    # Strip trailing OpenRouter tags such as ":free" or snapshot suffixes if exact key is a prefix
    best_key = ""
    for key in MODEL_PRICING_PER_1M:
        if key == "default":
            continue
        if (normalized.startswith(key) or base.startswith(key)) and len(key) > len(best_key):
            best_key = key
    if best_key:
        return MODEL_PRICING_PER_1M[best_key]

    return MODEL_PRICING_PER_1M["default"]


def estimate_cost_usd(
    model: str,
    prompt_tokens: int,
    completion_tokens: int,
    reasoning_tokens: int = 0,
) -> float:
    """Estimate USD cost for a single LLM call using conservative per-1M-token rates."""
    pricing = _lookup_pricing(model)
    p_tok = max(0, int(prompt_tokens))
    c_tok = max(0, int(completion_tokens))
    r_tok = max(0, int(reasoning_tokens))

    input_cost = (p_tok / _TOKENS_PER_MILLION) * float(pricing["input"])
    output_cost = ((c_tok + r_tok) / _TOKENS_PER_MILLION) * float(pricing["output"])
    return round(input_cost + output_cost, 10)


class BudgetLedger:
    """Thread-safe daily USD spend tracker with UTC-day rollover and atomic persistence."""

    def __init__(
        self,
        daily_cap_usd: float = 0.0,
        interactive_reserve_fraction: float = 0.10,
        persist_path: Optional[Union[str, os.PathLike[str]]] = None,
        paused: bool = False,
    ) -> None:
        self._lock = threading.RLock()
        self._daily_cap_usd = max(0.0, float(daily_cap_usd))
        self._interactive_reserve_fraction = min(1.0, max(0.0, float(interactive_reserve_fraction)))
        self._persist_path = os.fspath(persist_path) if persist_path is not None else None
        self._paused = bool(paused)

        self._utc_day = _utc_day_str()
        self._spent_usd = 0.0
        self._reserved_usd = 0.0
        self._reservations: Dict[str, Dict[str, Any]] = {}
        self._total_calls = 0
        self._prompt_tokens = 0
        self._completion_tokens = 0
        self._reasoning_tokens = 0
        self._by_priority: Dict[str, float] = {}
        self._by_model: Dict[str, Dict[str, Any]] = {}
        self._by_bot: Dict[str, float] = {}

        if self._persist_path:
            self._load_persisted_state()

    def _reset_day_unlocked(self, new_day: str) -> None:
        self._utc_day = new_day
        self._spent_usd = 0.0
        self._reserved_usd = 0.0
        self._reservations.clear()
        self._total_calls = 0
        self._prompt_tokens = 0
        self._completion_tokens = 0
        self._reasoning_tokens = 0
        self._by_priority.clear()
        self._by_model.clear()
        self._by_bot.clear()

    def _rollover_if_needed_unlocked(self) -> bool:
        today = _utc_day_str()
        if today != self._utc_day:
            self._reset_day_unlocked(today)
            return True
        return False

    def _record_usage_unlocked(
        self,
        model: str,
        prompt_tokens: int,
        completion_tokens: int,
        reasoning_tokens: int,
        priority_class: str,
        bot_guid: int,
    ) -> float:
        p_tok = max(0, int(prompt_tokens))
        c_tok = max(0, int(completion_tokens))
        r_tok = max(0, int(reasoning_tokens))
        cost = estimate_cost_usd(model, p_tok, c_tok, r_tok)

        self._spent_usd = round(self._spent_usd + cost, 10)
        self._total_calls += 1
        self._prompt_tokens += p_tok
        self._completion_tokens += c_tok
        self._reasoning_tokens += r_tok

        prio_key = str(priority_class or "autonomous")
        self._by_priority[prio_key] = round(self._by_priority.get(prio_key, 0.0) + cost, 10)

        model_key = str(model or "unknown")
        model_entry = self._by_model.get(model_key)
        if model_entry is None:
            model_entry = {
                "calls": 0,
                "prompt_tokens": 0,
                "completion_tokens": 0,
                "reasoning_tokens": 0,
                "cost_usd": 0.0,
            }
            self._by_model[model_key] = model_entry
        model_entry["calls"] += 1
        model_entry["prompt_tokens"] += p_tok
        model_entry["completion_tokens"] += c_tok
        model_entry["reasoning_tokens"] += r_tok
        model_entry["cost_usd"] = round(model_entry["cost_usd"] + cost, 10)

        bot_key = str(int(bot_guid))
        self._by_bot[bot_key] = round(self._by_bot.get(bot_key, 0.0) + cost, 10)

        self._persist_unlocked()
        return cost

    def set_paused(self, paused: bool) -> None:
        """Set the authoritative panic/pause switch for paid LLM calls."""
        with self._lock:
            self._paused = bool(paused)
            self._persist_unlocked()

    def is_paused(self) -> bool:
        """Return whether paid LLM calls are currently paused."""
        with self._lock:
            return self._paused

    def _can_spend_unlocked(self, estimated_usd: float, priority_class: str) -> Tuple[bool, str]:
        if self._paused:
            return False, "paid_llm_paused"

        est = float(estimated_usd)
        if not math.isfinite(est):
            return False, "invalid_estimate"
        if est < 0.0:
            est = 0.0

        # Aligned with C++ commit e2f93f7: daily_cap_usd <= 0.0 means unlimited.
        if self._daily_cap_usd <= 0.0:
            return True, "ok"

        projected = self._spent_usd + self._reserved_usd + est
        if priority_class == _INTERACTIVE_PRIORITY:
            if projected <= self._daily_cap_usd + 1e-12:
                return True, "ok"
            return False, "daily_cap_exceeded"

        reserve_usd = self._daily_cap_usd * self._interactive_reserve_fraction
        autonomous_cap = max(0.0, self._daily_cap_usd - reserve_usd)
        if projected <= autonomous_cap + 1e-12:
            return True, "ok"
        if projected <= self._daily_cap_usd + 1e-12:
            return False, "interactive_reserve_protected"
        return False, "daily_cap_exceeded"

    def can_spend(
        self,
        estimated_usd: float,
        priority_class: str = "autonomous",
    ) -> Tuple[bool, str]:
        """Check whether an estimated spend is allowed under the daily cap and reserve policy."""
        with self._lock:
            self._rollover_if_needed_unlocked()
            return self._can_spend_unlocked(estimated_usd, priority_class)

    def try_reserve(
        self,
        estimated_usd: float,
        priority_class: str = "autonomous",
    ) -> Optional[str]:
        """Atomically reserve budget for an in-flight call; returns reservation ID or None."""
        with self._lock:
            self._rollover_if_needed_unlocked()
            allowed, _ = self._can_spend_unlocked(estimated_usd, priority_class)
            if not allowed:
                return None

            est = max(0.0, float(estimated_usd))
            reservation_id = uuid.uuid4().hex
            self._reservations[reservation_id] = {
                "estimated_usd": est,
                "priority_class": str(priority_class or "autonomous"),
                "utc_day": self._utc_day,
            }
            self._reserved_usd = round(self._reserved_usd + est, 10)
            return reservation_id

    def commit_reservation(
        self,
        reservation_id: str,
        model: str,
        prompt_tokens: int,
        completion_tokens: int,
        reasoning_tokens: int = 0,
        bot_guid: int = 0,
    ) -> float:
        """Finalize a reservation using actual token usage and return the billed USD cost."""
        with self._lock:
            self._rollover_if_needed_unlocked()
            entry = self._reservations.pop(reservation_id, None)
            priority_class = "autonomous"
            if entry is not None:
                priority_class = str(entry.get("priority_class", "autonomous"))
                if entry.get("utc_day") == self._utc_day:
                    self._reserved_usd = round(
                        max(0.0, self._reserved_usd - float(entry.get("estimated_usd", 0.0))),
                        10,
                    )

            return self._record_usage_unlocked(
                model=model,
                prompt_tokens=prompt_tokens,
                completion_tokens=completion_tokens,
                reasoning_tokens=reasoning_tokens,
                priority_class=priority_class,
                bot_guid=bot_guid,
            )

    def release_reservation(self, reservation_id: str) -> None:
        """Release a previously reserved budget hold without recording usage."""
        with self._lock:
            self._rollover_if_needed_unlocked()
            entry = self._reservations.pop(reservation_id, None)
            if entry is not None and entry.get("utc_day") == self._utc_day:
                self._reserved_usd = round(
                    max(0.0, self._reserved_usd - float(entry.get("estimated_usd", 0.0))),
                    10,
                )

    def record_usage(
        self,
        model: str,
        prompt_tokens: int,
        completion_tokens: int,
        reasoning_tokens: int = 0,
        priority_class: str = "autonomous",
        bot_guid: int = 0,
    ) -> float:
        """Record actual token usage directly without a prior reservation."""
        with self._lock:
            self._rollover_if_needed_unlocked()
            return self._record_usage_unlocked(
                model=model,
                prompt_tokens=prompt_tokens,
                completion_tokens=completion_tokens,
                reasoning_tokens=reasoning_tokens,
                priority_class=priority_class,
                bot_guid=bot_guid,
            )

    def _snapshot_unlocked(self) -> Dict[str, Any]:
        reserve_usd = round(self._daily_cap_usd * self._interactive_reserve_fraction, 10)
        autonomous_cap = round(max(0.0, self._daily_cap_usd - reserve_usd), 10)
        committed = self._spent_usd + self._reserved_usd
        return {
            "utc_day": self._utc_day,
            "paused": self._paused,
            "daily_cap_usd": self._daily_cap_usd,
            "interactive_reserve_fraction": self._interactive_reserve_fraction,
            "interactive_reserve_usd": reserve_usd,
            "autonomous_cap_usd": autonomous_cap,
            "spent_usd": self._spent_usd,
            "reserved_usd": self._reserved_usd,
            "remaining_usd": round(max(0.0, self._daily_cap_usd - committed), 10),
            "remaining_autonomous_usd": round(max(0.0, autonomous_cap - committed), 10),
            "active_reservations": len(self._reservations),
            "total_calls": self._total_calls,
            "prompt_tokens": self._prompt_tokens,
            "completion_tokens": self._completion_tokens,
            "reasoning_tokens": self._reasoning_tokens,
            "by_priority": dict(self._by_priority),
            "by_model": {k: dict(v) for k, v in self._by_model.items()},
            "by_bot": dict(self._by_bot),
        }

    def snapshot(self) -> Dict[str, Any]:
        """Return a JSON-safe snapshot of current daily budget usage with no secrets."""
        with self._lock:
            self._rollover_if_needed_unlocked()
            return self._snapshot_unlocked()

    def _load_persisted_state(self) -> None:
        if not self._persist_path or not os.path.exists(self._persist_path):
            return
        try:
            with open(self._persist_path, "r", encoding="utf-8") as fh:
                data = json.load(fh)
        except (OSError, ValueError, TypeError) as exc:
            logger.warning("Failed to load budget ledger state from %s: %s", self._persist_path, exc)
            return

        if not isinstance(data, dict):
            return
        if data.get("utc_day") != self._utc_day:
            return

        if "paused" in data:
            self._paused = self._paused or bool(data.get("paused"))
        self._spent_usd = max(0.0, float(data.get("spent_usd", 0.0)))
        self._total_calls = max(0, int(data.get("total_calls", 0)))
        self._prompt_tokens = max(0, int(data.get("prompt_tokens", 0)))
        self._completion_tokens = max(0, int(data.get("completion_tokens", 0)))
        self._reasoning_tokens = max(0, int(data.get("reasoning_tokens", 0)))

        by_priority = data.get("by_priority")
        if isinstance(by_priority, dict):
            self._by_priority = {str(k): max(0.0, float(v)) for k, v in by_priority.items()}

        by_model = data.get("by_model")
        if isinstance(by_model, dict):
            cleaned_models: Dict[str, Dict[str, Any]] = {}
            for k, v in by_model.items():
                if isinstance(v, dict):
                    cleaned_models[str(k)] = {
                        "calls": max(0, int(v.get("calls", 0))),
                        "prompt_tokens": max(0, int(v.get("prompt_tokens", 0))),
                        "completion_tokens": max(0, int(v.get("completion_tokens", 0))),
                        "reasoning_tokens": max(0, int(v.get("reasoning_tokens", 0))),
                        "cost_usd": max(0.0, float(v.get("cost_usd", 0.0))),
                    }
            self._by_model = cleaned_models

        by_bot = data.get("by_bot")
        if isinstance(by_bot, dict):
            self._by_bot = {str(k): max(0.0, float(v)) for k, v in by_bot.items()}

    def _persist_unlocked(self) -> None:
        if not self._persist_path:
            return
        target = os.path.abspath(self._persist_path)
        parent = os.path.dirname(target)
        os.makedirs(parent, exist_ok=True)
        payload = json.dumps(self._snapshot_unlocked(), indent=2, sort_keys=True)

        tmp_path: Optional[str] = None
        try:
            with tempfile.NamedTemporaryFile(
                mode="w",
                encoding="utf-8",
                dir=parent,
                prefix=".friend_budget_",
                suffix=".tmp",
                delete=False,
            ) as tmp:
                tmp_path = tmp.name
                tmp.write(payload)
                tmp.flush()
                os.fsync(tmp.fileno())
            os.replace(tmp_path, target)
            tmp_path = None
        finally:
            if tmp_path and os.path.exists(tmp_path):
                try:
                    os.remove(tmp_path)
                except OSError:
                    pass
