"""Clean-room post-fight spell rotation oracle for mod-twow-azeroth-friend.

Audits observed combat casts against declarative per-spec expectations:
- `core`: essential spells expected in every non-truncated fight of sufficient duration
- `situational`: allowed spells without penalty
- `never`: forbidden spells that always raise a warning if cast
- `signature`: talent-identifying spells used for spec inference

Pure Python 3 standard library only; zero external dependencies.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Dict, Iterable, List, Optional, Sequence, Tuple


@dataclass(frozen=True)
class SpellOracleSpec:
    spec_id: str
    core: Tuple[str, ...] = ()
    situational: Tuple[str, ...] = ()
    never: Tuple[str, ...] = ()
    signature: Tuple[str, ...] = ()
    first_rank_levels: Dict[str, int] = field(default_factory=dict)
    min_active_s: float = 12.0


@dataclass(frozen=True)
class SpellOracleFinding:
    code: str
    severity: str  # "warn" or "info"
    spell: str
    message: str


@dataclass(frozen=True)
class SpellOracleVerdict:
    spec_id: str
    status: str  # "pass", "warn", or "na"
    reason: str
    missing_core: Tuple[str, ...] = ()
    forbidden_cast: Tuple[str, ...] = ()
    off_list: Tuple[str, ...] = ()
    findings: Tuple[SpellOracleFinding, ...] = ()


def _norm(name: str) -> str:
    return " ".join(str(name or "").strip().lower().split())


def judge_fight_spells(
    spec: SpellOracleSpec,
    cast_counts: Dict[str, int],
    *,
    bot_level: int = 60,
    active_seconds: float = 0.0,
    truncated: bool = False,
) -> SpellOracleVerdict:
    """Evaluate a bot's cast counts from a single fight against a SpellOracleSpec."""
    if active_seconds < spec.min_active_s:
        return SpellOracleVerdict(
            spec_id=spec.spec_id,
            status="na",
            reason=f"fight_too_short ({active_seconds:.1f}s < {spec.min_active_s:.1f}s)",
        )

    normalized_casts: Dict[str, int] = {}
    for raw_name, count in (cast_counts or {}).items():
        n = _norm(raw_name)
        if not n or int(count or 0) <= 0:
            continue
        normalized_casts[n] = normalized_casts.get(n, 0) + int(count)

    core_set = {_norm(s) for s in spec.core if _norm(s)}
    situational_set = {_norm(s) for s in spec.situational if _norm(s)}
    never_set = {_norm(s) for s in spec.never if _norm(s)}
    signature_set = {_norm(s) for s in spec.signature if _norm(s)}
    level_gates = {_norm(k): int(v) for k, v in (spec.first_rank_levels or {}).items()}

    missing_core: List[str] = []
    forbidden_cast: List[str] = []
    off_list: List[str] = []
    findings: List[SpellOracleFinding] = []

    if not truncated:
        for spell in sorted(core_set):
            req_lvl = level_gates.get(spell, 1)
            if bot_level < req_lvl:
                continue
            if normalized_casts.get(spell, 0) <= 0:
                missing_core.append(spell)
                findings.append(SpellOracleFinding(
                    code="missing_core",
                    severity="warn",
                    spell=spell,
                    message=f"Expected core spell '{spell}' was not cast during fight.",
                ))

    for spell in sorted(never_set):
        if normalized_casts.get(spell, 0) > 0:
            forbidden_cast.append(spell)
            findings.append(SpellOracleFinding(
                code="forbidden_cast",
                severity="warn",
                spell=spell,
                message=f"Forbidden spell '{spell}' was cast {normalized_casts[spell]} time(s).",
            ))

    known_allowed = core_set | situational_set | signature_set | never_set
    for spell in sorted(normalized_casts.keys()):
        if spell not in known_allowed:
            off_list.append(spell)
            findings.append(SpellOracleFinding(
                code="off_list",
                severity="info",
                spell=spell,
                message=f"Off-list spell '{spell}' observed ({normalized_casts[spell]} cast(s)).",
            ))

    if missing_core or forbidden_cast:
        return SpellOracleVerdict(
            spec_id=spec.spec_id,
            status="warn",
            reason="core_missing_or_forbidden_cast",
            missing_core=tuple(missing_core),
            forbidden_cast=tuple(forbidden_cast),
            off_list=tuple(off_list),
            findings=tuple(findings),
        )

    return SpellOracleVerdict(
        spec_id=spec.spec_id,
        status="pass",
        reason="ok",
        off_list=tuple(off_list),
        findings=tuple(findings),
    )


def infer_spec_from_signatures(
    cast_counts: Dict[str, int],
    specs: Sequence[SpellOracleSpec],
) -> Optional[str]:
    """Return the spec_id with the highest number of observed signature casts."""
    normalized_casts = {_norm(k): int(v or 0) for k, v in (cast_counts or {}).items() if int(v or 0) > 0}
    best_id: Optional[str] = None
    best_hits = 0
    for spec in specs:
        hits = sum(1 for sig in spec.signature if normalized_casts.get(_norm(sig), 0) > 0)
        if hits > best_hits:
            best_hits = hits
            best_id = spec.spec_id
    return best_id
