"""Pure-stdlib, thread-safe mind primitives for mod-twow-azeroth-friend (v1.5.0).

Provides:
- InsightStore: per-(bot_guid, peer_guid) distilled 1-2 sentence facts with strict
  peer isolation and bounded per-bot retention.
- GoalHierarchy: dataclass representing long-term arc, session goal, and immediate action.
- EventDrivenReplanGate: cooldown + state-signature gate to suppress redundant LLM calls.
- try_zero_token_fast_path: deterministic parser for simple direct bot commands.
- select_model_tier: lightweight router between fast and reasoning models.
- PriorityLaneQueue: thread-safe dual-lane queue where interactive items always jump
  ahead of background/autonomous items.
- build_grounded_prompt_sections: cache-friendly prompt builder with static persona first.
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass, field
import re
import threading
import time
from typing import Any, Deque, Dict, Iterable, List, Optional, Sequence, Tuple


_WHITESPACE_RE = re.compile(r"\s+")
_SENTENCE_SPLIT_RE = re.compile(r"(?<=[.!?])\s+")

# Leading polite/address filler stripped before fast-path matching.
_LEADING_FILLER_RE = re.compile(
    r"^(?:(?:hey|hi|yo|ok|okay|please|pls|plz|can you|could you|would you)\s+)+",
    re.IGNORECASE,
)
_TRAILING_FILLER_RE = re.compile(
    r"(?:\s+(?:please|pls|plz|now|real quick|thanks|ty))+$",
    re.IGNORECASE,
)
_TRAILING_PUNCT_RE = re.compile(r"[.!]+$")

# Reject ambiguous, negated, conditional, or multi-step utterances from zero-token fast path.
_FAST_PATH_REJECT_RE = re.compile(
    r"(?:\?|\b(?:don't|dont|do not|never|not|stop\s+following\s+if|if|when|unless|why|how|what|before|after|then|instead|maybe|later)\b)",
    re.IGNORECASE,
)

# Exact/simple command patterns mapped to canonical intent names.
_FAST_PATH_PATTERNS: Tuple[Tuple[str, re.Pattern[str]], ...] = (
    ("dismount", re.compile(r"^(?:dismount|get off(?: your)? mount|unmount)$", re.IGNORECASE)),
    ("mount", re.compile(r"^(?:mount|mount up|get on(?: your)? mount)$", re.IGNORECASE)),
    ("buff", re.compile(r"^(?:buff|buff up|rebuff|buff me|buff us|cast buffs?)$", re.IGNORECASE)),
    ("drink", re.compile(r"^(?:drink|get mana|restore mana|sit and drink)$", re.IGNORECASE)),
    ("eat", re.compile(r"^(?:eat|food|eat food|restore health|sit and eat)$", re.IGNORECASE)),
    ("wait", re.compile(r"^(?:wait|hold|hold on|hold up|wait here|hold position)$", re.IGNORECASE)),
    ("stay", re.compile(r"^(?:stay|stay here|stand here|stay put)$", re.IGNORECASE)),
    ("vendor", re.compile(r"^(?:vendor|sell|sell junk|sell trash|sell gray|sell grey)$", re.IGNORECASE)),
    ("repair", re.compile(r"^(?:repair|fix gear|repair gear|repair items?)$", re.IGNORECASE)),
    ("follow", re.compile(r"^(?:follow|follow me|come|come here|come with me|with me)$", re.IGNORECASE)),
    ("loot", re.compile(r"^(?:loot|loot all|pick up loot|grab loot)$", re.IGNORECASE)),
    ("stop", re.compile(r"^(?:stop|halt|cease|cancel|abort|stand down)$", re.IGNORECASE)),
    ("attack", re.compile(r"^(?:attack|kill|engage|pull|attack target|attack my target)$", re.IGNORECASE)),
    ("help", re.compile(r"^(?:help|help me|assist|assist me|commands)$", re.IGNORECASE)),
)


def _distill_fact(text: str, max_chars: int) -> str:
    """Normalize text to at most 2 concise sentences within max_chars."""
    cleaned = _WHITESPACE_RE.sub(" ", str(text or "")).strip()
    if not cleaned:
        return ""
    sentences = [s.strip() for s in _SENTENCE_SPLIT_RE.split(cleaned) if s.strip()]
    distilled = " ".join(sentences[:2]) if sentences else cleaned
    if len(distilled) > max_chars:
        if max_chars <= 3:
            distilled = distilled[:max_chars]
        else:
            cutoff = max_chars - 3
            truncated = distilled[:cutoff].rstrip()
            last_space = truncated.rfind(" ")
            if last_space >= cutoff // 2:
                truncated = truncated[:last_space].rstrip()
            distilled = truncated + "..."
    return distilled


@dataclass
class _InsightEntry:
    peer_guid: int
    text: str
    updated_at: float


class InsightStore:
    """Thread-safe store of distilled facts keyed by (bot_guid, peer_guid).

    Enforces strict peer_guid isolation on reads and caps total stored facts per bot.
    """

    DEFAULT_MAX_CHARS = 240
    DEFAULT_MAX_PER_BOT = 16

    def __init__(
        self,
        max_chars: int = DEFAULT_MAX_CHARS,
        max_per_bot: int = DEFAULT_MAX_PER_BOT,
    ) -> None:
        if max_chars < 1:
            raise ValueError("max_chars must be >= 1")
        if max_per_bot < 1:
            raise ValueError("max_per_bot must be >= 1")
        self.max_chars = int(max_chars)
        self.max_per_bot = int(max_per_bot)
        self._lock = threading.RLock()
        self._entries: Dict[int, List[_InsightEntry]] = {}

    def add(
        self,
        bot_guid: int,
        peer_guid: int,
        text: str,
        *,
        now: Optional[float] = None,
    ) -> Optional[str]:
        """Distill and store a fact for (bot_guid, peer_guid)."""
        bot_key = int(bot_guid)
        peer_key = int(peer_guid)
        fact = _distill_fact(text, self.max_chars)
        if not fact:
            return None
        ts = time.time() if now is None else float(now)
        fact_norm = fact.casefold()

        with self._lock:
            bucket = self._entries.setdefault(bot_key, [])
            for idx, existing in enumerate(bucket):
                if existing.peer_guid == peer_key and existing.text.casefold() == fact_norm:
                    existing.text = fact
                    existing.updated_at = ts
                    bucket.append(bucket.pop(idx))
                    return fact

            bucket.append(_InsightEntry(peer_guid=peer_key, text=fact, updated_at=ts))
            if len(bucket) > self.max_per_bot:
                overflow = len(bucket) - self.max_per_bot
                del bucket[:overflow]
            return fact

    def get(self, bot_guid: int, peer_guid: int) -> List[str]:
        """Return facts belonging strictly to (bot_guid, peer_guid)."""
        bot_key = int(bot_guid)
        peer_key = int(peer_guid)
        with self._lock:
            bucket = self._entries.get(bot_key)
            if not bucket:
                return []
            return [entry.text for entry in bucket if entry.peer_guid == peer_key]

    def list_for_peer(self, bot_guid: int, peer_guid: int) -> List[str]:
        """Alias for get(bot_guid, peer_guid)."""
        return self.get(bot_guid, peer_guid)

    def clear_peer(self, bot_guid: int, peer_guid: int) -> int:
        """Remove all stored insights for (bot_guid, peer_guid)."""
        bot_key = int(bot_guid)
        peer_key = int(peer_guid)
        with self._lock:
            bucket = self._entries.get(bot_key)
            if not bucket:
                return 0
            before = len(bucket)
            kept = [entry for entry in bucket if entry.peer_guid != peer_key]
            removed = before - len(kept)
            if kept:
                self._entries[bot_key] = kept
            else:
                self._entries.pop(bot_key, None)
            return removed

    def forget_bot(self, bot_guid: int) -> int:
        """Remove all stored insights for bot_guid."""
        with self._lock:
            bucket = self._entries.pop(int(bot_guid), None)
            return len(bucket) if bucket else 0

    def count(
        self,
        bot_guid: Optional[int] = None,
        peer_guid: Optional[int] = None,
    ) -> int:
        """Return the number of stored facts, optionally filtered by bot/peer."""
        with self._lock:
            if bot_guid is None:
                if peer_guid is None:
                    return sum(len(b) for b in self._entries.values())
                peer_key = int(peer_guid)
                return sum(
                    1
                    for b in self._entries.values()
                    for entry in b
                    if entry.peer_guid == peer_key
                )
            bucket = self._entries.get(int(bot_guid))
            if not bucket:
                return 0
            if peer_guid is None:
                return len(bucket)
            peer_key = int(peer_guid)
            return sum(1 for entry in bucket if entry.peer_guid == peer_key)


@dataclass
class GoalHierarchy:
    """Three-tier goal state for a companion bot."""

    long_term_arc: str = ""
    session_goal: str = ""
    immediate_action: str = ""
    updated_at: float = field(default_factory=time.time)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "long_term_arc": self.long_term_arc,
            "session_goal": self.session_goal,
            "immediate_action": self.immediate_action,
            "updated_at": self.updated_at,
        }

    def format_compact(self) -> str:
        parts: List[str] = []
        if self.long_term_arc:
            parts.append(f"arc: {self.long_term_arc}")
        if self.session_goal:
            parts.append(f"session: {self.session_goal}")
        if self.immediate_action:
            parts.append(f"now: {self.immediate_action}")
        return " | ".join(parts)


class EventDrivenReplanGate:
    """Thread-safe gate preventing redundant replans on cooldown or unchanged state."""

    def __init__(self) -> None:
        self._lock = threading.RLock()
        self._last_sig: Dict[int, str] = {}
        self._last_replan_at: Dict[int, float] = {}
        self._total_checks = 0
        self._allowed = 0
        self._suppressed_cooldown = 0
        self._suppressed_unchanged = 0
        self._allowed_by_reason: Dict[str, int] = {}

    def should_replan(
        self,
        bot_guid: int,
        state_sig: str,
        trigger_reason: str = "",
        now: Optional[float] = None,
        min_cooldown_s: float = 15.0,
    ) -> bool:
        """Return True when the bot should run a new plan cycle."""
        bot_key = int(bot_guid)
        sig = str(state_sig or "")
        reason = str(trigger_reason or "").strip()
        ts = time.time() if now is None else float(now)
        cooldown = max(0.0, float(min_cooldown_s))

        with self._lock:
            self._total_checks += 1
            last_ts = self._last_replan_at.get(bot_key)
            if last_ts is not None:
                if (ts - last_ts) < cooldown:
                    self._suppressed_cooldown += 1
                    return False
                if self._last_sig.get(bot_key) == sig and not reason:
                    self._suppressed_unchanged += 1
                    return False

            self._last_replan_at[bot_key] = ts
            self._last_sig[bot_key] = sig
            self._allowed += 1
            if reason:
                self._allowed_by_reason[reason] = self._allowed_by_reason.get(reason, 0) + 1
            return True

    def stats(self) -> Dict[str, Any]:
        """Return a thread-safe snapshot of gate counters."""
        with self._lock:
            return {
                "total_checks": self._total_checks,
                "allowed": self._allowed,
                "suppressed_cooldown": self._suppressed_cooldown,
                "suppressed_unchanged": self._suppressed_unchanged,
                "tracked_bots": len(self._last_replan_at),
                "allowed_by_reason": dict(self._allowed_by_reason),
            }

    def reset(self, bot_guid: Optional[int] = None) -> None:
        """Clear gate state for one bot or all bots."""
        with self._lock:
            if bot_guid is None:
                self._last_sig.clear()
                self._last_replan_at.clear()
                self._total_checks = 0
                self._allowed = 0
                self._suppressed_cooldown = 0
                self._suppressed_unchanged = 0
                self._allowed_by_reason.clear()
            else:
                key = int(bot_guid)
                self._last_sig.pop(key, None)
                self._last_replan_at.pop(key, None)


def try_zero_token_fast_path(text: str) -> Optional[dict]:
    """Match simple direct commands without calling an LLM."""
    raw = _WHITESPACE_RE.sub(" ", str(text or "")).strip()
    if not raw or len(raw) > 64:
        return None
    if _FAST_PATH_REJECT_RE.search(raw):
        return None

    normalized = _TRAILING_PUNCT_RE.sub("", raw).strip()
    normalized = _LEADING_FILLER_RE.sub("", normalized).strip()
    normalized = _TRAILING_FILLER_RE.sub("", normalized).strip()
    normalized = _TRAILING_PUNCT_RE.sub("", normalized).strip()
    if not normalized:
        return None

    for intent, pattern in _FAST_PATH_PATTERNS:
        if pattern.match(normalized):
            return {
                "intent": intent,
                "action": intent,
                "params": {},
                "zero_token": True,
                "matched": normalized.lower(),
            }
    return None


def select_model_tier(
    is_interactive: bool,
    is_novel: bool,
    fast_model: str,
    reasoning_model: str,
) -> str:
    """Choose the reasoning tier for interactive/novel turns, else the fast tier."""
    fast = str(fast_model or "").strip()
    reasoning = str(reasoning_model or "").strip()
    if is_interactive or is_novel:
        return reasoning or fast
    return fast or reasoning


class PriorityLaneQueue:
    """Thread-safe queue where interactive items always precede background items."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._not_empty = threading.Condition(self._lock)
        self._interactive: Deque[Any] = deque()
        self._background: Deque[Any] = deque()

    def push(self, item: Any, *, interactive: bool = False) -> None:
        """Enqueue an item in the interactive or background lane."""
        with self._not_empty:
            if interactive:
                self._interactive.append(item)
            else:
                self._background.append(item)
            self._not_empty.notify()

    def pop(self, timeout: Optional[float] = None) -> Any:
        """Pop the highest-priority item, or return None if empty (after optional timeout)."""
        with self._not_empty:
            if not self._interactive and not self._background:
                if timeout is None or timeout <= 0:
                    return None
                deadline = time.monotonic() + float(timeout)
                while not self._interactive and not self._background:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        return None
                    self._not_empty.wait(timeout=remaining)
            if self._interactive:
                return self._interactive.popleft()
            if self._background:
                return self._background.popleft()
            return None

    def counts(self) -> Dict[str, int]:
        """Return current lane sizes."""
        with self._lock:
            return {
                "interactive": len(self._interactive),
                "background": len(self._background),
                "total": len(self._interactive) + len(self._background),
            }

    def __len__(self) -> int:
        with self._lock:
            return len(self._interactive) + len(self._background)


def _format_section_value(value: Any) -> str:
    if value is None:
        return ""
    if isinstance(value, GoalHierarchy):
        return value.format_compact()
    if isinstance(value, str):
        return _WHITESPACE_RE.sub(" ", value).strip()
    if isinstance(value, dict):
        parts = []
        for k, v in value.items():
            fv = _format_section_value(v)
            if fv:
                parts.append(f"{k}={fv}")
        return "; ".join(parts)
    if isinstance(value, (list, tuple, set)):
        items = [_format_section_value(v) for v in value]
        return "; ".join(item for item in items if item)
    if isinstance(value, Iterable):
        items = [_format_section_value(v) for v in value]
        return "; ".join(item for item in items if item)
    return _WHITESPACE_RE.sub(" ", str(value)).strip()


def build_grounded_prompt_sections(
    static_persona: str,
    *,
    drives: Any = None,
    goals: Any = None,
    insights: Any = None,
    receipts: Any = None,
    memories: Any = None,
    prefix_cache_order: bool = True,
    max_chars: int = 1200,
) -> str:
    """Build a bounded grounded prompt block with static persona first for prefix caching."""
    budget = max(0, int(max_chars))
    if budget == 0:
        return ""

    persona_text = _format_section_value(static_persona)
    persona_block = f"[PERSONA] {persona_text}" if persona_text else ""

    dynamic_specs: Sequence[Tuple[str, Any]] = (
        ("DRIVES", drives),
        ("GOALS", goals),
        ("INSIGHTS", insights),
        ("RECEIPTS", receipts),
        ("MEMORIES", memories),
    )
    dynamic_blocks: List[str] = []
    for label, raw_value in dynamic_specs:
        formatted = _format_section_value(raw_value)
        if formatted:
            dynamic_blocks.append(f"[{label}] {formatted}")

    if prefix_cache_order:
        ordered = ([persona_block] if persona_block else []) + dynamic_blocks
    else:
        ordered = dynamic_blocks + ([persona_block] if persona_block else [])

    if not ordered:
        return ""

    output_lines: List[str] = []
    used = 0
    for block in ordered:
        sep = 1 if output_lines else 0
        if used + sep + len(block) <= budget:
            output_lines.append(block)
            used += sep + len(block)
            continue

        remaining = budget - used - sep
        if remaining >= 12:
            clipped = block[: remaining - 3].rstrip()
            output_lines.append(clipped + "...")
        elif not output_lines and budget > 3:
            output_lines.append(block[: budget - 3].rstrip() + "...")
        elif not output_lines:
            output_lines.append(block[:budget])
        break

    return "\n".join(output_lines)


__all__ = [
    "InsightStore",
    "GoalHierarchy",
    "EventDrivenReplanGate",
    "try_zero_token_fast_path",
    "select_model_tier",
    "PriorityLaneQueue",
    "build_grounded_prompt_sections",
]
