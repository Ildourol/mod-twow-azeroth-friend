"""Declarative, bounded encounter tactics & SpellRef validation.

Ported from turtle-agent's `internal/tactics` package with strict bounds
(`MAX_LIST = 32`, `MAX_YARDS = 60`, `DEFAULT_YARD = 10`) and safe read-only
formatting for optional LLM context injection. Never bypasses ActionQueue
allowlists or owner_command authority.
"""

from __future__ import annotations

import threading
from dataclasses import dataclass, field
from typing import Any, Callable, Dict, List, Optional

MAX_LIST = 32
MAX_YARDS = 60.0
DEFAULT_YARD = 10.0


@dataclass(frozen=True)
class SpellRef:
    """Reference to a spell by positive ID or non-empty trimmed name."""

    id: int = 0
    name: str = ""

    @classmethod
    def from_raw(cls, raw: Any) -> "SpellRef":
        if isinstance(raw, cls):
            return cls(id=int(raw.id or 0), name=(raw.name or "").strip())
        if isinstance(raw, int) and not isinstance(raw, bool):
            return cls(id=raw, name="")
        if isinstance(raw, str):
            return cls(id=0, name=raw.strip())
        if isinstance(raw, dict):
            return cls(
                id=int(raw.get("id") or 0),
                name=str(raw.get("name") or "").strip(),
            )
        raise ValueError(f"Invalid SpellRef value: {raw!r}")

    def validate(self, label: str, name_ok: Optional[Callable[[str], bool]] = None) -> None:
        if self.id < 0:
            raise ValueError(f"{label}: spell id must be positive, got {self.id}")
        if self.id == 0 and not self.name:
            raise ValueError(f"{label}: an empty spell")
        if self.id == 0 and name_ok is not None and not name_ok(self.name):
            raise ValueError(f"{label}: no spell is named {self.name!r}")

    def matches(self, spell_id: int = 0, spell_name: str = "") -> bool:
        if self.id > 0:
            return int(spell_id or 0) == self.id
        if not self.name:
            return False
        return (spell_name or "").strip().lower() == self.name.lower()

    def to_dict(self) -> Dict[str, Any]:
        if self.id > 0:
            return {"id": self.id}
        return {"name": self.name}

    def label(self) -> str:
        return f"#{self.id}" if self.id > 0 else self.name


@dataclass(frozen=True)
class MoveOut:
    """Rule to move out of a cast or ground effect."""

    cast: Optional[SpellRef] = None
    ground: Optional[SpellRef] = None
    yards: float = 0.0

    @classmethod
    def from_raw(cls, raw: Any) -> "MoveOut":
        if isinstance(raw, cls):
            return raw
        if not isinstance(raw, dict):
            raise ValueError(f"move_out entry must be an object, got {type(raw).__name__}")
        cast = SpellRef.from_raw(raw["cast"]) if raw.get("cast") is not None else None
        ground = SpellRef.from_raw(raw["ground"]) if raw.get("ground") is not None else None
        yards = float(raw.get("yards") or 0.0)
        return cls(cast=cast, ground=ground, yards=yards)

    def yards_of(self) -> float:
        return self.yards if self.yards > 0 else DEFAULT_YARD

    def validate(self, idx: int, name_ok: Optional[Callable[[str], bool]] = None) -> None:
        if (self.cast is None) == (self.ground is None):
            raise ValueError(f"move_out[{idx}]: specify exactly one of cast and ground")
        if self.ground is not None and self.yards != 0:
            raise ValueError(
                f"move_out[{idx}]: yards goes with cast (ground effect has its own radius)"
            )
        if self.yards < 0 or self.yards > MAX_YARDS:
            raise ValueError(f"move_out[{idx}]: yards {self.yards}, use 1-{int(MAX_YARDS)}")
        ref = self.cast if self.cast is not None else self.ground
        assert ref is not None
        ref.validate(f"move_out[{idx}]", name_ok=name_ok)

    def to_dict(self) -> Dict[str, Any]:
        out: Dict[str, Any] = {}
        if self.cast is not None:
            out["cast"] = self.cast.to_dict()
            if self.yards > 0:
                out["yards"] = self.yards
        elif self.ground is not None:
            out["ground"] = self.ground.to_dict()
        return out


@dataclass
class TacticsBlock:
    """Bounded declarative tactics block for an encounter or bot."""

    kill_first: List[int] = field(default_factory=list)
    never_target: List[int] = field(default_factory=list)
    interrupt: List[SpellRef] = field(default_factory=list)
    dispel: List[SpellRef] = field(default_factory=list)
    no_dispel: List[SpellRef] = field(default_factory=list)
    move_out: List[MoveOut] = field(default_factory=list)

    def is_empty(self) -> bool:
        return not (
            self.kill_first
            or self.never_target
            or self.interrupt
            or self.dispel
            or self.no_dispel
            or self.move_out
        )

    @classmethod
    def from_dict(
        cls,
        data: Optional[Dict[str, Any]],
        name_ok: Optional[Callable[[str], bool]] = None,
    ) -> "TacticsBlock":
        if not data:
            return cls()
        if not isinstance(data, dict):
            raise ValueError("tactics must be a JSON object")

        def _parse_ids(key: str) -> List[int]:
            vals = data.get(key) or []
            if not isinstance(vals, list):
                raise ValueError(f"{key} must be a list")
            out: List[int] = []
            for v in vals:
                if isinstance(v, bool):
                    raise ValueError(f"{key}: invalid boolean entry")
                out.append(int(v))
            return out

        def _parse_refs(key: str) -> List[SpellRef]:
            vals = data.get(key) or []
            if not isinstance(vals, list):
                raise ValueError(f"{key} must be a list")
            return [SpellRef.from_raw(item) for item in vals]

        raw_move = data.get("move_out") or []
        if not isinstance(raw_move, list):
            raise ValueError("move_out must be a list")

        block = cls(
            kill_first=_parse_ids("kill_first"),
            never_target=_parse_ids("never_target"),
            interrupt=_parse_refs("interrupt"),
            dispel=_parse_refs("dispel"),
            no_dispel=_parse_refs("no_dispel"),
            move_out=[MoveOut.from_raw(item) for item in raw_move],
        )
        block.validate(name_ok=name_ok)
        return block

    def validate(self, name_ok: Optional[Callable[[str], bool]] = None) -> None:
        lists = (
            ("kill_first", self.kill_first),
            ("never_target", self.never_target),
            ("interrupt", self.interrupt),
            ("dispel", self.dispel),
            ("no_dispel", self.no_dispel),
            ("move_out", self.move_out),
        )
        for name, items in lists:
            if len(items) > MAX_LIST:
                raise ValueError(f"{name}: {len(items)} entries, at most {MAX_LIST}")

        for entry in self.kill_first:
            if entry <= 0:
                raise ValueError(f"kill_first: invalid entry {entry}")

        kill_set = set(self.kill_first)
        for entry in self.never_target:
            if entry <= 0:
                raise ValueError(f"never_target: invalid entry {entry}")
            if entry in kill_set:
                raise ValueError(f"entry {entry} is in both kill_first and never_target")

        for label, refs in (
            ("interrupt", self.interrupt),
            ("dispel", self.dispel),
            ("no_dispel", self.no_dispel),
        ):
            for ref in refs:
                ref.validate(label, name_ok=name_ok)

        for idx, move_rule in enumerate(self.move_out):
            move_rule.validate(idx, name_ok=name_ok)

    def to_dict(self) -> Dict[str, Any]:
        out: Dict[str, Any] = {}
        if self.kill_first:
            out["kill_first"] = list(self.kill_first)
        if self.never_target:
            out["never_target"] = list(self.never_target)
        if self.interrupt:
            out["interrupt"] = [r.to_dict() for r in self.interrupt]
        if self.dispel:
            out["dispel"] = [r.to_dict() for r in self.dispel]
        if self.no_dispel:
            out["no_dispel"] = [r.to_dict() for r in self.no_dispel]
        if self.move_out:
            out["move_out"] = [m.to_dict() for m in self.move_out]
        return out

    def format_context(self, max_chars: int = 400) -> str:
        """Render a compact, bounded summary for optional planner context."""
        if self.is_empty():
            return ""
        parts: List[str] = []
        if self.kill_first:
            parts.append("kill_first=" + ",".join(str(x) for x in self.kill_first[:8]))
        if self.never_target:
            parts.append("never_target=" + ",".join(str(x) for x in self.never_target[:8]))
        if self.interrupt:
            parts.append("interrupt=" + ",".join(r.label() for r in self.interrupt[:8]))
        if self.dispel:
            parts.append("dispel=" + ",".join(r.label() for r in self.dispel[:8]))
        if self.no_dispel:
            parts.append("no_dispel=" + ",".join(r.label() for r in self.no_dispel[:8]))
        if self.move_out:
            m_strs = []
            for m in self.move_out[:6]:
                if m.cast is not None:
                    m_strs.append(f"cast:{m.cast.label()}@{int(m.yards_of())}y")
                elif m.ground is not None:
                    m_strs.append(f"ground:{m.ground.label()}")
            parts.append("move_out=" + ",".join(m_strs))
        text = "TACTICS: " + "; ".join(parts)
        if len(text) > max_chars:
            return text[: max(0, max_chars - 3)] + "..."
        return text


@dataclass
class _TacticsEntry:
    block: TacticsBlock
    owner_guid: Optional[int] = None
    control_revision: Optional[int] = None


class TacticsStore:
    """Thread-safe in-memory store for validated TacticsBlock rules per bot."""

    def __init__(self, name_ok: Optional[Callable[[str], bool]] = None) -> None:
        self._lock = threading.Lock()
        self._by_bot: Dict[int, _TacticsEntry] = {}
        self._name_ok = name_ok

    @staticmethod
    def _matches_scope(
        entry: _TacticsEntry,
        owner_guid: Optional[int],
        control_revision: Optional[int],
    ) -> bool:
        if entry.owner_guid is not None:
            if owner_guid is None or int(owner_guid) <= 0 or int(owner_guid) != entry.owner_guid:
                return False
        if entry.control_revision is not None:
            if control_revision is None or int(control_revision) != entry.control_revision:
                return False
        return True

    def set_tactics(
        self,
        bot_guid: int,
        raw: Optional[Dict[str, Any]],
        *,
        owner_guid: Optional[int] = None,
        control_revision: Optional[int] = None,
    ) -> TacticsBlock:
        block = TacticsBlock.from_dict(raw, name_ok=self._name_ok)
        norm_owner = int(owner_guid) if owner_guid is not None and int(owner_guid) > 0 else None
        norm_rev = int(control_revision) if control_revision is not None else None
        with self._lock:
            if block.is_empty():
                self._by_bot.pop(int(bot_guid), None)
            else:
                self._by_bot[int(bot_guid)] = _TacticsEntry(
                    block=block,
                    owner_guid=norm_owner,
                    control_revision=norm_rev,
                )
        return block

    def get_tactics(
        self,
        bot_guid: int,
        *,
        owner_guid: Optional[int] = None,
        control_revision: Optional[int] = None,
    ) -> TacticsBlock:
        with self._lock:
            entry = self._by_bot.get(int(bot_guid))
            if entry is None:
                return TacticsBlock()
            if not self._matches_scope(entry, owner_guid, control_revision):
                return TacticsBlock()
            return entry.block

    def get_tactics_context(
        self,
        bot_guid: int,
        *,
        owner_guid: Optional[int] = None,
        control_revision: Optional[int] = None,
        max_chars: int = 400,
    ) -> str:
        block = self.get_tactics(
            bot_guid,
            owner_guid=owner_guid,
            control_revision=control_revision,
        )
        return block.format_context(max_chars=max_chars)

    def clear_tactics(
        self,
        bot_guid: int,
        *,
        owner_guid: Optional[int] = None,
        control_revision: Optional[int] = None,
    ) -> bool:
        with self._lock:
            entry = self._by_bot.get(int(bot_guid))
            if entry is None:
                return False
            if (owner_guid is not None or control_revision is not None) and not self._matches_scope(
                entry, owner_guid, control_revision
            ):
                return False
            return self._by_bot.pop(int(bot_guid), None) is not None

    def snapshot(self) -> Dict[str, Dict[str, Any]]:
        with self._lock:
            return {str(k): v.block.to_dict() for k, v in self._by_bot.items()}
