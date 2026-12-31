"""Living AI Companions Python mirror for mod-twow-azeroth-friend.

1:1 mirror of ``src/AzerothFriendLivingBrain.h`` / ``.cpp`` using pure Python 3
standard library only. Thread-safe and portable across Windows, Linux, and ARM64.
"""

from __future__ import annotations

from collections import deque
from dataclasses import asdict, dataclass, field
from enum import IntEnum
import json
import math
import os
from pathlib import Path
import tempfile
import threading
from typing import Any, Deque, Dict, List, Optional, Tuple


_MASK64 = 0xFFFFFFFFFFFFFFFF
_SCHEMA_VERSION = 1


def _clamp01(value: float, fallback: float = 0.0) -> float:
    if not isinstance(value, (int, float)) or not math.isfinite(value):
        return fallback
    if value < 0.0:
        return 0.0
    if value > 1.0:
        return 1.0
    return float(value)


def _clamp_range(value: float, lo: float, hi: float, fallback: float = 0.0) -> float:
    if not isinstance(value, (int, float)) or not math.isfinite(value):
        return fallback
    if value < lo:
        return lo
    if value > hi:
        return hi
    return float(value)


def _clamp_int(value: int, lo: int, hi: int) -> int:
    if value < lo:
        return lo
    if value > hi:
        return hi
    return int(value)


def _sanitize_field(raw: str, max_len: int) -> str:
    if not raw:
        return ""
    out: List[str] = []
    for ch in raw:
        if len(out) >= max_len:
            break
        code = ord(ch)
        if code < 0x20 or code == 0x7F:
            out.append(" ")
        elif ch == "|" or ch == ";":
            out.append("/")
        else:
            out.append(ch)
    return "".join(out)


def _format_pct(unit: float) -> str:
    clamped = _clamp01(unit, 0.0)
    return str(int(round(clamped * 100.0)))


def _splitmix64(state: int) -> Tuple[int, int]:
    """Deterministic SplitMix64 step matching ``AzerothFriend::AiMmo::SplitMix64``."""
    state = (state + 0x9E3779B97F4A7C15) & _MASK64
    z = state
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & _MASK64
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & _MASK64
    z = (z ^ (z >> 31)) & _MASK64
    return z, state


def _unit_float(state: int) -> Tuple[float, int]:
    val, next_state = _splitmix64(state)
    return float(val >> 40) / float(1 << 24), next_state


def _trait_range(state: int, lo: float, hi: float) -> Tuple[float, int]:
    u, next_state = _unit_float(state)
    return lo + (hi - lo) * u, next_state


# ---------------------------------------------------------------------------
# Enums & parsing helpers
# ---------------------------------------------------------------------------


class AutonomyLevel(IntEnum):
    MANUAL = 0
    ASSISTED = 1
    SEMI_AUTONOMOUS = 2
    AUTONOMOUS = 3
    LIVING_PLAYER = 4


_AUTONOMY_NAMES: Dict[AutonomyLevel, str] = {
    AutonomyLevel.MANUAL: "manual",
    AutonomyLevel.ASSISTED: "assisted",
    AutonomyLevel.SEMI_AUTONOMOUS: "semi_autonomous",
    AutonomyLevel.AUTONOMOUS: "autonomous",
    AutonomyLevel.LIVING_PLAYER: "living_player",
}


def autonomy_level_to_string(level: AutonomyLevel) -> str:
    return _AUTONOMY_NAMES.get(AutonomyLevel(level), "semi_autonomous")


def parse_autonomy_level(raw: str | int) -> AutonomyLevel:
    """Parse an autonomy level from string or int; raises ``ValueError`` if invalid."""
    if isinstance(raw, AutonomyLevel):
        return raw
    if isinstance(raw, int) and not isinstance(raw, bool):
        if 0 <= raw <= 4:
            return AutonomyLevel(raw)
        raise ValueError(f"Invalid autonomy level: {raw!r}")
    if not isinstance(raw, str):
        raise ValueError(f"Invalid autonomy level: {raw!r}")

    s = raw.strip().lower()
    if s in ("0", "manual"):
        return AutonomyLevel.MANUAL
    if s in ("1", "assisted"):
        return AutonomyLevel.ASSISTED
    if s in ("2", "semi", "semi_autonomous", "semiautonomous"):
        return AutonomyLevel.SEMI_AUTONOMOUS
    if s in ("3", "auto", "autonomous"):
        return AutonomyLevel.AUTONOMOUS
    if s in ("4", "living", "living_player", "livingplayer"):
        return AutonomyLevel.LIVING_PLAYER
    raise ValueError(f"Invalid autonomy level: {raw!r}")


class MemoryCategory(IntEnum):
    WORKING = 0
    EPISODIC = 1
    SEMANTIC = 2
    SOCIAL = 3
    TACTICAL = 4


_MEMORY_CATEGORY_NAMES: Dict[MemoryCategory, str] = {
    MemoryCategory.WORKING: "working",
    MemoryCategory.EPISODIC: "episodic",
    MemoryCategory.SEMANTIC: "semantic",
    MemoryCategory.SOCIAL: "social",
    MemoryCategory.TACTICAL: "tactical",
}


def memory_category_to_string(cat: MemoryCategory) -> str:
    return _MEMORY_CATEGORY_NAMES.get(MemoryCategory(cat), "episodic")


class MemoryProvenance(IntEnum):
    VERIFIED_EVENT = 0
    PLAYER_INFO = 1
    INTERPRETATION = 2
    LLM_HYPOTHESIS = 3


_MEMORY_PROVENANCE_NAMES: Dict[MemoryProvenance, str] = {
    MemoryProvenance.VERIFIED_EVENT: "verified_event",
    MemoryProvenance.PLAYER_INFO: "player_info",
    MemoryProvenance.INTERPRETATION: "interpretation",
    MemoryProvenance.LLM_HYPOTHESIS: "llm_hypothesis",
}


def memory_provenance_to_string(prov: MemoryProvenance) -> str:
    return _MEMORY_PROVENANCE_NAMES.get(MemoryProvenance(prov), "verified_event")


class AmbitionHorizon(IntEnum):
    IMMEDIATE = 0
    SHORT_TERM = 1
    LONG_TERM = 2


_AMBITION_HORIZON_NAMES: Dict[AmbitionHorizon, str] = {
    AmbitionHorizon.IMMEDIATE: "immediate",
    AmbitionHorizon.SHORT_TERM: "short_term",
    AmbitionHorizon.LONG_TERM: "long_term",
}


def ambition_horizon_to_string(horizon: AmbitionHorizon) -> str:
    return _AMBITION_HORIZON_NAMES.get(AmbitionHorizon(horizon), "short_term")


class AmbitionStatus(IntEnum):
    ACTIVE = 0
    SUSPENDED = 1
    COMPLETED = 2
    FAILED = 3
    CANCELLED = 4


_AMBITION_STATUS_NAMES: Dict[AmbitionStatus, str] = {
    AmbitionStatus.ACTIVE: "active",
    AmbitionStatus.SUSPENDED: "suspended",
    AmbitionStatus.COMPLETED: "completed",
    AmbitionStatus.FAILED: "failed",
    AmbitionStatus.CANCELLED: "cancelled",
}


def ambition_status_to_string(status: AmbitionStatus) -> str:
    return _AMBITION_STATUS_NAMES.get(AmbitionStatus(status), "active")


# ---------------------------------------------------------------------------
# Data models (1:1 with AzerothFriendLivingBrain.h)
# ---------------------------------------------------------------------------


_PERSONALITY_FIELDS: Tuple[str, ...] = (
    "courage",
    "curiosity",
    "sociability",
    "loyalty",
    "patience",
    "ambition",
    "caution",
    "generosity",
    "competitiveness",
    "humour",
    "independence",
    "discipline",
    "exploration_pref",
    "risk_tolerance",
)


@dataclass
class PersonalityVector:
    """14-dimension simulated personality vector (0..1)."""

    courage: float = 0.50
    curiosity: float = 0.50
    sociability: float = 0.50
    loyalty: float = 0.70
    patience: float = 0.50
    ambition: float = 0.50
    caution: float = 0.50
    generosity: float = 0.50
    competitiveness: float = 0.50
    humour: float = 0.50
    independence: float = 0.50
    discipline: float = 0.50
    exploration_pref: float = 0.50
    risk_tolerance: float = 0.50

    def clamp(self) -> "PersonalityVector":
        for name in _PERSONALITY_FIELDS:
            setattr(self, name, _clamp01(getattr(self, name), 0.50))
        return self

    def apply_drift(self, delta: "PersonalityVector", rate: float = 0.05) -> "PersonalityVector":
        """Apply bounded experience-driven drift (capped to [-0.04, +0.04] per event)."""
        r = _clamp_range(rate, 0.0, 0.25, 0.0)
        for name in _PERSONALITY_FIELDS:
            d = getattr(delta, name)
            if not isinstance(d, (int, float)) or not math.isfinite(d):
                continue
            capped = _clamp_range(float(d) * r, -0.04, 0.04, 0.0)
            setattr(self, name, getattr(self, name) + capped)
        return self.clamp()

    def copy(self) -> "PersonalityVector":
        return PersonalityVector(**asdict(self))


def initial_personality_for(bot_guid: int, role_hint: int = 0) -> PersonalityVector:
    """Deterministic initial personality via SplitMix64 (matches C++ implementation)."""
    rng = (
        (int(bot_guid) & _MASK64)
        ^ (((int(role_hint) & 0xFFFFFFFF) * 0x9E3779B97F4A7C15) & _MASK64)
        ^ 0xA1F0B3C5D7E91234
    ) & _MASK64

    courage, rng = _trait_range(rng, 0.25, 0.85)
    curiosity, rng = _trait_range(rng, 0.20, 0.88)
    sociability, rng = _trait_range(rng, 0.20, 0.90)
    loyalty, rng = _trait_range(rng, 0.45, 0.95)
    patience, rng = _trait_range(rng, 0.25, 0.85)
    ambition, rng = _trait_range(rng, 0.25, 0.90)
    caution, rng = _trait_range(rng, 0.20, 0.85)
    generosity, rng = _trait_range(rng, 0.25, 0.88)
    competitiveness, rng = _trait_range(rng, 0.20, 0.88)
    humour, rng = _trait_range(rng, 0.15, 0.90)
    independence, rng = _trait_range(rng, 0.20, 0.85)
    discipline, rng = _trait_range(rng, 0.30, 0.90)
    exploration_pref, rng = _trait_range(rng, 0.20, 0.90)
    risk_tolerance, rng = _trait_range(rng, 0.20, 0.85)

    p = PersonalityVector(
        courage=courage,
        curiosity=curiosity,
        sociability=sociability,
        loyalty=loyalty,
        patience=patience,
        ambition=ambition,
        caution=caution,
        generosity=generosity,
        competitiveness=competitiveness,
        humour=humour,
        independence=independence,
        discipline=discipline,
        exploration_pref=exploration_pref,
        risk_tolerance=risk_tolerance,
    )

    role = int(role_hint) & 0xFFFFFFFF
    if role == 1:  # tank
        p.courage += 0.10
        p.discipline += 0.08
    elif role == 2:  # healer
        p.patience += 0.08
        p.generosity += 0.08
        p.caution += 0.06
    elif role == 3:  # dps
        p.competitiveness += 0.08
        p.ambition += 0.06

    return p.clamp()


_NEEDS_FIELDS: Tuple[str, ...] = (
    "safety",
    "rest",
    "recovery",
    "equipment_maintenance",
    "resource_acquisition",
    "progression",
    "exploration",
    "social_interaction",
    "achievement",
    "companionship",
    "novelty",
)


@dataclass
class SimulatedNeeds:
    """11 simulated needs (0..1) influencing activity selection."""

    safety: float = 0.20
    rest: float = 0.20
    recovery: float = 0.15
    equipment_maintenance: float = 0.10
    resource_acquisition: float = 0.30
    progression: float = 0.50
    exploration: float = 0.40
    social_interaction: float = 0.35
    achievement: float = 0.40
    companionship: float = 0.40
    novelty: float = 0.35

    def clamp(self) -> "SimulatedNeeds":
        for name in _NEEDS_FIELDS:
            setattr(self, name, _clamp01(getattr(self, name), 0.25))
        return self

    def copy(self) -> "SimulatedNeeds":
        return SimulatedNeeds(**asdict(self))


@dataclass
class RelationshipState:
    bot_guid: int = 0
    peer_guid: int = 0
    peer_kind: str = "player"  # owner | player | companion | party_member | npc
    familiarity: float = 0.0
    trust: float = 0.50
    loyalty: float = 0.50
    friendship: float = 0.0
    respect: float = 0.50
    shared_experiences: int = 0
    cooperation_count: int = 0
    last_interaction_ms: int = 0


@dataclass
class BrainMemoryEntry:
    id: int = 0
    bot_guid: int = 0
    peer_guid: int = 0
    category: MemoryCategory = MemoryCategory.EPISODIC
    provenance: MemoryProvenance = MemoryProvenance.VERIFIED_EVENT
    confidence: float = 1.0
    importance: int = 2  # 1..5
    summary: str = ""
    tags: str = ""
    created_ms: int = 0
    expires_ms: int = 0  # 0 = no expiry


@dataclass
class TacticalExperience:
    context_key: str = ""
    success_count: int = 0
    failure_count: int = 0
    confidence: float = 0.50
    preferred_strategy: str = ""
    last_outcome: str = "unknown"
    last_failure_reason: str = ""
    cooldown_until_ms: int = 0
    updated_ms: int = 0


@dataclass
class CompanionAmbition:
    id: int = 0
    bot_guid: int = 0
    horizon: AmbitionHorizon = AmbitionHorizon.SHORT_TERM
    goal_type: str = ""
    target_ref: str = ""
    title: str = ""
    status: AmbitionStatus = AmbitionStatus.ACTIVE
    priority: int = 50
    progress_pct: int = 0
    failure_count: int = 0
    cooldown_until_ms: int = 0
    resume_note: str = ""
    updated_ms: int = 0


@dataclass
class ActivityContext:
    bot_guid: int = 0
    now_ms: int = 0
    level: int = 1
    hp_pct: float = 100.0
    mana_pct: float = 100.0
    durability_pct: float = 100.0
    free_bag_slots: int = 16
    in_combat: bool = False
    in_group: bool = False
    in_dungeon: bool = False
    has_owner_command: bool = False
    owner_online: bool = True
    has_quest_available: bool = True
    has_unexplored_nearby: bool = True
    has_gather_node_nearby: bool = False
    has_repair_npc_nearby: bool = False
    has_party_ready_for_dungeon: bool = False
    has_resumable_goal: bool = False


@dataclass
class ActivityChoice:
    activity: str = ""
    score: float = 0.0
    reason: str = ""
    tier: int = 0  # 0=reflex, 1=routine, 2=contextual, 3=strategic


@dataclass
class SignificantEvent:
    bot_guid: int = 0
    peer_guid: int = 0
    event_type: str = ""
    context_key: str = ""
    detail: str = ""
    succeeded: bool = True
    importance: int = 3  # 1..5 (reflection runs when >= 3)
    now_ms: int = 0


@dataclass
class SocialSuggestion:
    should_speak: bool = False
    topic: str = ""
    line: str = ""
    reason: str = ""


@dataclass
class CompanionBrainProfile:
    bot_guid: int = 0
    owner_guid: int = 0
    autonomy: AutonomyLevel = AutonomyLevel.SEMI_AUTONOMOUS
    mood: str = "neutral"
    confidence: float = 0.60
    personality: PersonalityVector = field(default_factory=PersonalityVector)
    needs: SimulatedNeeds = field(default_factory=SimulatedNeeds)
    current_intention: str = ""
    last_activity: str = ""
    last_decision_reason: str = ""
    last_decision_ms: int = 0
    last_reflection_ms: int = 0
    last_social_initiative_ms: int = 0
    updated_ms: int = 0


def _copy_profile(prof: CompanionBrainProfile) -> CompanionBrainProfile:
    return CompanionBrainProfile(
        bot_guid=prof.bot_guid,
        owner_guid=prof.owner_guid,
        autonomy=prof.autonomy,
        mood=prof.mood,
        confidence=prof.confidence,
        personality=prof.personality.copy(),
        needs=prof.needs.copy(),
        current_intention=prof.current_intention,
        last_activity=prof.last_activity,
        last_decision_reason=prof.last_decision_reason,
        last_decision_ms=prof.last_decision_ms,
        last_reflection_ms=prof.last_reflection_ms,
        last_social_initiative_ms=prof.last_social_initiative_ms,
        updated_ms=prof.updated_ms,
    )


# ---------------------------------------------------------------------------
# Thread-safe runtime facade
# ---------------------------------------------------------------------------


class LivingBrainRuntime:
    """Thread-safe Living Brain runtime mirroring C++ ``LivingBrainRuntime``."""

    MAX_MEMORIES_PER_BOT = 64
    MAX_RELATIONSHIPS_PER_BOT = 64
    MAX_AMBITIONS_PER_BOT = 16
    MAX_TACTICS_PER_BOT = 64

    def __init__(self) -> None:
        self._lock = threading.RLock()
        self._next_memory_id = 1
        self._next_ambition_id = 1
        self._profiles: Dict[int, CompanionBrainProfile] = {}
        self._relationships: Dict[int, Dict[int, RelationshipState]] = {}
        self._memories: Dict[int, Deque[BrainMemoryEntry]] = {}
        self._tactics: Dict[int, Dict[str, TacticalExperience]] = {}
        self._ambitions: Dict[int, Deque[CompanionAmbition]] = {}

    def _ensure_profile_locked(
        self,
        bot_guid: int,
        owner_guid: int = 0,
        role_hint: int = 0,
        now_ms: int = 0,
    ) -> CompanionBrainProfile:
        prof = self._profiles.get(bot_guid)
        if prof is not None:
            if owner_guid != 0 and prof.owner_guid == 0:
                prof.owner_guid = owner_guid
            return prof

        prof = CompanionBrainProfile(
            bot_guid=bot_guid,
            owner_guid=owner_guid,
            autonomy=AutonomyLevel.SEMI_AUTONOMOUS,
            mood="neutral",
            confidence=0.60,
            personality=initial_personality_for(bot_guid, role_hint),
            needs=SimulatedNeeds(),
            updated_ms=now_ms,
        )
        self._profiles[bot_guid] = prof
        return prof

    # -- Profile & autonomy -------------------------------------------------

    def ensure_profile(
        self,
        bot_guid: int,
        owner_guid: int = 0,
        role_hint: int = 0,
        now_ms: int = 0,
    ) -> CompanionBrainProfile:
        with self._lock:
            return _copy_profile(self._ensure_profile_locked(bot_guid, owner_guid, role_hint, now_ms))

    def get_profile(self, bot_guid: int) -> CompanionBrainProfile:
        with self._lock:
            prof = self._profiles.get(bot_guid)
            if prof is not None:
                return _copy_profile(prof)
            return CompanionBrainProfile(
                bot_guid=bot_guid,
                personality=initial_personality_for(bot_guid, 0),
                needs=SimulatedNeeds(),
            )

    def set_autonomy_level(self, bot_guid: int, level: AutonomyLevel | str | int, now_ms: int = 0) -> bool:
        parsed = parse_autonomy_level(level)
        with self._lock:
            prof = self._ensure_profile_locked(bot_guid, 0, 0, now_ms)
            prof.autonomy = parsed
            prof.updated_ms = now_ms
            return True

    def get_autonomy_level(self, bot_guid: int) -> AutonomyLevel:
        with self._lock:
            prof = self._profiles.get(bot_guid)
            return prof.autonomy if prof is not None else AutonomyLevel.SEMI_AUTONOMOUS

    def update_needs(self, bot_guid: int, needs: SimulatedNeeds, now_ms: int = 0) -> None:
        with self._lock:
            prof = self._ensure_profile_locked(bot_guid, 0, 0, now_ms)
            prof.needs = needs.copy().clamp()
            prof.updated_ms = now_ms

    # -- Relationships (strictly peer-isolated) -----------------------------

    def record_interaction(
        self,
        bot_guid: int,
        peer_guid: int,
        peer_kind: str,
        familiarity_delta: float,
        trust_delta: float,
        friendship_delta: float,
        respect_delta: float,
        shared_experience: bool,
        cooperated: bool,
        now_ms: int,
    ) -> RelationshipState:
        with self._lock:
            peer_map = self._relationships.setdefault(bot_guid, {})
            rel = peer_map.get(peer_guid)
            if rel is None:
                if len(peer_map) >= self.MAX_RELATIONSHIPS_PER_BOT:
                    oldest_peer = min(peer_map, key=lambda pg: peer_map[pg].last_interaction_ms)
                    del peer_map[oldest_peer]
                rel = RelationshipState(
                    bot_guid=bot_guid,
                    peer_guid=peer_guid,
                    peer_kind=_sanitize_field(peer_kind or "player", 24),
                )
                peer_map[peer_guid] = rel

            if peer_kind:
                rel.peer_kind = _sanitize_field(peer_kind, 24)
            rel.familiarity = _clamp01(
                rel.familiarity + (familiarity_delta if math.isfinite(familiarity_delta) else 0.0)
            )
            rel.trust = _clamp01(rel.trust + (trust_delta if math.isfinite(trust_delta) else 0.0))
            rel.friendship = _clamp01(
                rel.friendship + (friendship_delta if math.isfinite(friendship_delta) else 0.0)
            )
            rel.respect = _clamp01(rel.respect + (respect_delta if math.isfinite(respect_delta) else 0.0))
            if shared_experience:
                rel.shared_experiences += 1
            if cooperated:
                rel.cooperation_count += 1
            if rel.peer_kind == "owner" and cooperated:
                rel.loyalty = _clamp01(rel.loyalty + 0.01)
            rel.last_interaction_ms = now_ms
            return RelationshipState(**asdict(rel))

    def get_relationship(self, bot_guid: int, peer_guid: int) -> RelationshipState:
        with self._lock:
            peer_map = self._relationships.get(bot_guid)
            if peer_map is not None:
                rel = peer_map.get(peer_guid)
                if rel is not None:
                    return RelationshipState(**asdict(rel))
            return RelationshipState(bot_guid=bot_guid, peer_guid=peer_guid)

    def get_relationships(self, bot_guid: int, max_count: int = 16) -> List[RelationshipState]:
        with self._lock:
            peer_map = self._relationships.get(bot_guid)
            if not peer_map:
                return []
            ordered = sorted(peer_map.values(), key=lambda r: r.last_interaction_ms, reverse=True)
            return [RelationshipState(**asdict(r)) for r in ordered[:max_count]]

    # -- Categorized memory with provenance & deduplication -----------------

    def add_memory(
        self,
        bot_guid: int,
        peer_guid: int,
        category: MemoryCategory,
        provenance: MemoryProvenance,
        confidence: float,
        importance: int,
        summary: str,
        tags: str,
        now_ms: int,
        expires_ms: int = 0,
    ) -> BrainMemoryEntry:
        cat = MemoryCategory(category)
        prov = MemoryProvenance(provenance)
        clean_summary = _sanitize_field(summary, 320)
        clean_tags = _sanitize_field(tags, 160)
        clamped_imp = _clamp_int(importance, 1, 5)
        clamped_conf = _clamp01(confidence, 0.0)

        with self._lock:
            q = self._memories.setdefault(bot_guid, deque())
            for entry in reversed(q):
                if entry.category == cat and entry.peer_guid == peer_guid and entry.summary == clean_summary:
                    entry.importance = max(entry.importance, clamped_imp)
                    entry.created_ms = now_ms
                    # Never allow a lower-trust source (e.g. LLM_HYPOTHESIS) to overwrite VERIFIED_EVENT.
                    if int(prov) < int(entry.provenance):
                        entry.provenance = prov
                    entry.confidence = max(entry.confidence, clamped_conf)
                    return BrainMemoryEntry(**asdict(entry))

            entry = BrainMemoryEntry(
                id=self._next_memory_id,
                bot_guid=bot_guid,
                peer_guid=peer_guid,
                category=cat,
                provenance=prov,
                confidence=clamped_conf,
                importance=clamped_imp,
                summary=clean_summary,
                tags=clean_tags,
                created_ms=now_ms,
                expires_ms=expires_ms,
            )
            self._next_memory_id += 1
            q.append(entry)

            while len(q) > self.MAX_MEMORIES_PER_BOT:
                # Evict lowest-importance oldest entry.
                victim_idx = 0
                victim_imp = q[0].importance
                for idx, item in enumerate(q):
                    if item.importance < victim_imp:
                        victim_imp = item.importance
                        victim_idx = idx
                del q[victim_idx]

            return BrainMemoryEntry(**asdict(entry))

    def query_memories(
        self,
        bot_guid: int,
        peer_guid: int = 0,
        filter_by_category: bool = False,
        category: MemoryCategory = MemoryCategory.EPISODIC,
        max_count: int = 16,
        now_ms: int = 0,
    ) -> List[BrainMemoryEntry]:
        cat = MemoryCategory(category)
        with self._lock:
            q = self._memories.get(bot_guid)
            if not q:
                return []
            out: List[BrainMemoryEntry] = []
            for entry in reversed(q):
                if entry.expires_ms != 0 and now_ms != 0 and now_ms >= entry.expires_ms:
                    continue
                if entry.peer_guid != 0 and entry.peer_guid != peer_guid:
                    continue
                if filter_by_category and entry.category != cat:
                    continue
                out.append(BrainMemoryEntry(**asdict(entry)))
                if len(out) >= max_count:
                    break
            return out

    # -- Tactical learning with bounded failure backoff ---------------------

    def record_tactical_outcome(
        self,
        bot_guid: int,
        context_key: str,
        succeeded: bool,
        strategy: str,
        failure_reason: str,
        now_ms: int,
    ) -> TacticalExperience:
        key = _sanitize_field(context_key or "general", 96)
        with self._lock:
            bot_map = self._tactics.setdefault(bot_guid, {})
            tx = bot_map.get(key)
            if tx is None:
                if len(bot_map) >= self.MAX_TACTICS_PER_BOT:
                    oldest_key = min(bot_map, key=lambda k: bot_map[k].updated_ms)
                    del bot_map[oldest_key]
                tx = TacticalExperience(context_key=key)
                bot_map[key] = tx

            if succeeded:
                tx.success_count += 1
                tx.confidence = _clamp01(tx.confidence + 0.10 * (1.0 - tx.confidence))
                if strategy:
                    tx.preferred_strategy = _sanitize_field(strategy, 64)
                tx.last_outcome = "success"
                tx.last_failure_reason = ""
                tx.cooldown_until_ms = 0
            else:
                tx.failure_count += 1
                tx.confidence = _clamp01(tx.confidence - 0.12 * tx.confidence)
                tx.last_outcome = "failure"
                tx.last_failure_reason = _sanitize_field(failure_reason, 160)
                # Bounded exponential cooldown (30s, 60s, 120s, max 5m) only after >= 2 failures.
                if tx.failure_count >= 2:
                    shift = min(tx.failure_count - 2, 4)
                    backoff_ms = min(30000 << shift, 300000)
                    tx.cooldown_until_ms = now_ms + backoff_ms

            tx.updated_ms = now_ms
            return TacticalExperience(**asdict(tx))

    def get_tactical_experience(self, bot_guid: int, context_key: str) -> TacticalExperience:
        key = _sanitize_field(context_key or "general", 96)
        with self._lock:
            bot_map = self._tactics.get(bot_guid)
            if bot_map is not None:
                tx = bot_map.get(key)
                if tx is not None:
                    return TacticalExperience(**asdict(tx))
            return TacticalExperience(context_key=key)

    def is_context_on_failure_cooldown(self, bot_guid: int, context_key: str, now_ms: int) -> bool:
        key = _sanitize_field(context_key or "general", 96)
        with self._lock:
            bot_map = self._tactics.get(bot_guid)
            if bot_map is None:
                return False
            tx = bot_map.get(key)
            return tx is not None and tx.cooldown_until_ms > now_ms

    # -- Persistent ambitions with interrupt/resume -------------------------

    def add_or_update_ambition(
        self,
        bot_guid: int,
        horizon: AmbitionHorizon,
        goal_type: str,
        target_ref: str,
        title: str,
        priority: int,
        now_ms: int,
    ) -> CompanionAmbition:
        h = AmbitionHorizon(horizon)
        g_type = _sanitize_field(goal_type, 32)
        t_ref = _sanitize_field(target_ref, 64)
        clean_title = _sanitize_field(title, 120)
        clamped_prio = _clamp_int(priority, 0, 100)

        with self._lock:
            q = self._ambitions.setdefault(bot_guid, deque())
            for amb in q:
                if (
                    amb.horizon == h
                    and amb.goal_type == g_type
                    and amb.target_ref == t_ref
                    and amb.status in (AmbitionStatus.ACTIVE, AmbitionStatus.SUSPENDED)
                ):
                    amb.title = clean_title
                    amb.priority = clamped_prio
                    amb.updated_ms = now_ms
                    return CompanionAmbition(**asdict(amb))

            amb = CompanionAmbition(
                id=self._next_ambition_id,
                bot_guid=bot_guid,
                horizon=h,
                goal_type=g_type,
                target_ref=t_ref,
                title=clean_title,
                status=AmbitionStatus.ACTIVE,
                priority=clamped_prio,
                updated_ms=now_ms,
            )
            self._next_ambition_id += 1
            q.append(amb)

            while len(q) > self.MAX_AMBITIONS_PER_BOT:
                victim_idx = 0
                for idx, scan in enumerate(q):
                    victim = q[victim_idx]
                    scan_term = scan.status not in (AmbitionStatus.ACTIVE, AmbitionStatus.SUSPENDED)
                    victim_term = victim.status not in (AmbitionStatus.ACTIVE, AmbitionStatus.SUSPENDED)
                    if scan_term and not victim_term:
                        victim_idx = idx
                    elif scan_term == victim_term and scan.updated_ms < victim.updated_ms:
                        victim_idx = idx
                del q[victim_idx]

            return CompanionAmbition(**asdict(amb))

    def suspend_active_ambitions(self, bot_guid: int, resume_note: str, now_ms: int) -> bool:
        note = _sanitize_field(resume_note, 160)
        with self._lock:
            q = self._ambitions.get(bot_guid)
            if not q:
                return False
            any_suspended = False
            for amb in q:
                if amb.status == AmbitionStatus.ACTIVE:
                    amb.status = AmbitionStatus.SUSPENDED
                    amb.resume_note = note
                    amb.updated_ms = now_ms
                    any_suspended = True
            return any_suspended

    def resume_suspended_ambition(self, bot_guid: int, now_ms: int) -> bool:
        with self._lock:
            q = self._ambitions.get(bot_guid)
            if not q:
                return False
            best: Optional[CompanionAmbition] = None
            for amb in q:
                if amb.status == AmbitionStatus.SUSPENDED and amb.cooldown_until_ms <= now_ms:
                    if best is None or amb.priority > best.priority:
                        best = amb
            if best is None:
                return False
            best.status = AmbitionStatus.ACTIVE
            best.updated_ms = now_ms
            return True

    def complete_ambition(self, bot_guid: int, ambition_id: int, now_ms: int) -> bool:
        with self._lock:
            q = self._ambitions.get(bot_guid)
            if not q:
                return False
            for amb in q:
                if amb.id == ambition_id:
                    amb.status = AmbitionStatus.COMPLETED
                    amb.progress_pct = 100
                    amb.updated_ms = now_ms
                    return True
            return False

    def fail_ambition(self, bot_guid: int, ambition_id: int, reason: str, now_ms: int) -> bool:
        clean_reason = _sanitize_field(reason, 160)
        with self._lock:
            q = self._ambitions.get(bot_guid)
            if not q:
                return False
            for amb in q:
                if amb.id == ambition_id:
                    amb.failure_count += 1
                    amb.status = AmbitionStatus.FAILED
                    amb.resume_note = clean_reason
                    shift = min(amb.failure_count, 4)
                    amb.cooldown_until_ms = now_ms + min(30000 << shift, 300000)
                    amb.updated_ms = now_ms
                    return True
            return False

    def get_ambitions(self, bot_guid: int, active_or_suspended_only: bool = False) -> List[CompanionAmbition]:
        with self._lock:
            q = self._ambitions.get(bot_guid)
            if not q:
                return []
            items = [
                amb
                for amb in q
                if not active_or_suspended_only
                or amb.status in (AmbitionStatus.ACTIVE, AmbitionStatus.SUSPENDED)
            ]
            items.sort(key=lambda a: a.priority, reverse=True)
            return [CompanionAmbition(**asdict(a)) for a in items]

    # -- Deterministic zero-token activity selection ------------------------

    def select_next_activity(self, ctx: ActivityContext) -> ActivityChoice:
        with self._lock:
            prof = self._ensure_profile_locked(ctx.bot_guid, 0, 0, ctx.now_ms)
            p = prof.personality
            n = prof.needs

            def finish(activity: str, score: float, reason: str, tier: int) -> ActivityChoice:
                prof.last_activity = activity
                prof.last_decision_reason = reason
                prof.current_intention = activity
                prof.last_decision_ms = ctx.now_ms
                prof.updated_ms = ctx.now_ms
                return ActivityChoice(activity=activity, score=score, reason=reason, tier=tier)

            # Priority 1: explicit owner commands override ALL autonomy levels (0..4).
            if ctx.has_owner_command:
                return finish("follow_owner", 1.0, "owner_command_priority", 0)

            # Priority 2: combat & survival reflexes.
            if ctx.in_combat:
                return finish("combat_reflex", 0.98, "native_combat_reflex", 0)

            if prof.autonomy == AutonomyLevel.MANUAL:
                return finish("await_owner", 0.90, "manual_autonomy_level", 1)

            caution_recover_thresh = 35.0 + p.caution * 30.0
            if ctx.hp_pct < caution_recover_thresh or ctx.mana_pct < 25.0:
                return finish("recover", 0.92, "survival_recovery_threshold", 0)

            best = ActivityChoice(
                activity="rest",
                score=0.25 + n.rest * 0.25,
                reason="default_rest",
                tier=1,
            )

            def consider(name: str, score: float, reason: str, tier: int) -> None:
                if score > best.score:
                    best.activity = name
                    best.score = score
                    best.reason = reason
                    best.tier = tier

            if ctx.durability_pct < (30.0 + p.discipline * 25.0):
                consider(
                    "repair",
                    0.72 + p.discipline * 0.22 + n.equipment_maintenance * 0.15,
                    "equipment_maintenance",
                    1,
                )

            if ctx.free_bag_slots <= 2:
                consider("sell_inventory", 0.68 + p.discipline * 0.18, "low_bag_space", 1)

            if ctx.has_resumable_goal:
                consider(
                    "resume_goal",
                    0.62 + p.ambition * 0.20 + p.patience * 0.12,
                    "resume_interrupted_goal",
                    1,
                )

            if prof.autonomy >= AutonomyLevel.SEMI_AUTONOMOUS:
                if ctx.has_quest_available:
                    consider(
                        "quest",
                        0.45 + p.ambition * 0.30 + n.progression * 0.22,
                        "personality_ambition_quest",
                        1,
                    )

                if ctx.has_unexplored_nearby:
                    consider(
                        "explore",
                        0.40 + p.curiosity * 0.30 + p.exploration_pref * 0.25 + n.exploration * 0.18,
                        "personality_curiosity_explore",
                        1,
                    )

                if ctx.has_gather_node_nearby:
                    consider(
                        "gather",
                        0.38 + p.patience * 0.28 + n.resource_acquisition * 0.22,
                        "personality_resource_gather",
                        1,
                    )

                consider(
                    "socialize",
                    0.30 + p.sociability * 0.36 + n.social_interaction * 0.24,
                    "personality_social_drive",
                    1,
                )

            if prof.autonomy >= AutonomyLevel.AUTONOMOUS and ctx.has_party_ready_for_dungeon:
                consider(
                    "dungeon",
                    0.50 + p.courage * 0.25 + p.competitiveness * 0.20 + n.achievement * 0.18,
                    "autonomous_party_dungeon",
                    2,
                )

            return finish(best.activity, best.score, best.reason, best.tier)

    # -- Selective reflection -----------------------------------------------

    def reflect_on_event(self, ev: SignificantEvent) -> bool:
        if ev.importance < 3:
            return False

        with self._lock:
            prof = self._ensure_profile_locked(ev.bot_guid, 0, 0, ev.now_ms)
            prof.last_reflection_ms = ev.now_ms

            drift = PersonalityVector(
                courage=0.0,
                curiosity=0.0,
                sociability=0.0,
                loyalty=0.0,
                patience=0.0,
                ambition=0.0,
                caution=0.0,
                generosity=0.0,
                competitiveness=0.0,
                humour=0.0,
                independence=0.0,
                discipline=0.0,
                exploration_pref=0.0,
                risk_tolerance=0.0,
            )

            if ev.succeeded:
                prof.confidence = _clamp01(prof.confidence + 0.04)
                if ev.event_type in ("boss_kill", "dungeon_clear", "goal_complete"):
                    prof.mood = "proud"
                    drift.courage = 0.08
                    drift.ambition = 0.06
                elif ev.event_type == "social_help":
                    prof.mood = "cheerful"
                    drift.sociability = 0.06
                    drift.generosity = 0.06
            else:
                prof.confidence = _clamp01(prof.confidence - 0.05)
                if ev.event_type in ("wipe", "death"):
                    prof.mood = "cautious"
                    drift.caution = 0.08
                    drift.risk_tolerance = -0.06
                else:
                    prof.mood = "determined"
                    drift.patience = 0.05

            prof.personality.apply_drift(drift, 0.10)

            mem = BrainMemoryEntry(
                id=self._next_memory_id,
                bot_guid=ev.bot_guid,
                peer_guid=ev.peer_guid,
                category=(
                    MemoryCategory.TACTICAL
                    if ev.event_type in ("wipe", "boss_kill")
                    else MemoryCategory.EPISODIC
                ),
                provenance=MemoryProvenance.VERIFIED_EVENT,
                confidence=1.0,
                importance=_clamp_int(ev.importance, 1, 5),
                summary=_sanitize_field(f"{ev.event_type}: {ev.detail}", 320),
                tags=_sanitize_field(ev.context_key, 160),
                created_ms=ev.now_ms,
                expires_ms=0,
            )
            self._next_memory_id += 1
            q = self._memories.setdefault(ev.bot_guid, deque())
            q.append(mem)
            while len(q) > self.MAX_MEMORIES_PER_BOT:
                q.popleft()

            prof.updated_ms = ev.now_ms
            return True

    # -- Contextual, cooldown-gated social initiative -----------------------

    def evaluate_social_initiative(
        self,
        ctx: ActivityContext,
        peer_guid: int,
        min_cooldown_ms: int = 120000,
    ) -> SocialSuggestion:
        with self._lock:
            out = SocialSuggestion()
            prof = self._ensure_profile_locked(ctx.bot_guid, 0, 0, ctx.now_ms)
            if prof.autonomy < AutonomyLevel.ASSISTED or ctx.in_combat:
                out.reason = "autonomy_or_combat_gate"
                return out

            social_factor = 0.70 + (1.0 - prof.personality.sociability) * 0.60
            effective_cd = int(float(min_cooldown_ms) * social_factor)
            if (
                prof.last_social_initiative_ms != 0
                and ctx.now_ms < prof.last_social_initiative_ms + effective_cd
            ):
                out.reason = "cooldown"
                return out

            if ctx.durability_pct < 35.0:
                out.should_speak = True
                out.topic = "repair"
                out.line = "My gear is getting worn down — mind if we swing by a repair NPC soon?"
                out.reason = "low_durability"
            elif ctx.has_party_ready_for_dungeon and prof.personality.courage >= 0.45:
                out.should_speak = True
                out.topic = "dungeon"
                out.line = "Party looks ready — want to push into a dungeon run?"
                out.reason = "party_ready"
            elif ctx.has_resumable_goal:
                out.should_speak = True
                out.topic = "unfinished_goal"
                out.line = "Whenever you're ready, I still have an unfinished objective we can wrap up."
                out.reason = "resumable_goal"
            elif prof.mood == "cautious" and peer_guid != 0:
                out.should_speak = True
                out.topic = "concern"
                out.line = "That last pull was rough. Let's regroup and take a careful approach next time."
                out.reason = "post_wipe_concern"
            elif ctx.has_quest_available and prof.personality.sociability >= 0.55:
                out.should_speak = True
                out.topic = "quest"
                out.line = "I spotted a quest lead nearby if you feel like tackling it together."
                out.reason = "quest_opportunity"

            if out.should_speak:
                prof.last_social_initiative_ms = ctx.now_ms
            return out

    # -- Privacy-safe telemetry lines for addon Brain Inspector -------------

    def build_brain_inspector_lines(self, bot_guid: int, now_ms: int) -> List[str]:
        with self._lock:
            lines: List[str] = []
            prof = self._profiles.get(bot_guid)
            if prof is None:
                prof = CompanionBrainProfile(
                    bot_guid=bot_guid,
                    personality=initial_personality_for(bot_guid, 0),
                    needs=SimulatedNeeds(),
                )

            lines.append(
                f"BRAIN|bot={bot_guid}"
                f"|autonomy={autonomy_level_to_string(prof.autonomy)}"
                f"|mood={_sanitize_field(prof.mood, 24)}"
                f"|conf={_format_pct(prof.confidence)}"
                f"|intention={_sanitize_field(prof.current_intention or 'none', 48)}"
                f"|activity={_sanitize_field(prof.last_activity or 'idle', 48)}"
                f"|reason={_sanitize_field(prof.last_decision_reason or 'none', 64)}"
            )

            p = prof.personality
            lines.append(
                f"PERS|courage={_format_pct(p.courage)}"
                f"|curiosity={_format_pct(p.curiosity)}"
                f"|social={_format_pct(p.sociability)}"
                f"|loyalty={_format_pct(p.loyalty)}"
                f"|caution={_format_pct(p.caution)}"
                f"|ambition={_format_pct(p.ambition)}"
                f"|discipline={_format_pct(p.discipline)}"
                f"|explore={_format_pct(p.exploration_pref)}"
                f"|risk={_format_pct(p.risk_tolerance)}"
            )

            n = prof.needs
            lines.append(
                f"NEEDS|safety={_format_pct(n.safety)}"
                f"|rest={_format_pct(n.rest)}"
                f"|recover={_format_pct(n.recovery)}"
                f"|repair={_format_pct(n.equipment_maintenance)}"
                f"|prog={_format_pct(n.progression)}"
                f"|explore={_format_pct(n.exploration)}"
                f"|social={_format_pct(n.social_interaction)}"
            )

            amb_q = self._ambitions.get(bot_guid)
            if amb_q:
                emitted = 0
                for amb in amb_q:
                    if amb.status not in (AmbitionStatus.ACTIVE, AmbitionStatus.SUSPENDED):
                        continue
                    lines.append(
                        f"AMB|id={amb.id}"
                        f"|horizon={ambition_horizon_to_string(amb.horizon)}"
                        f"|type={_sanitize_field(amb.goal_type, 32)}"
                        f"|status={ambition_status_to_string(amb.status)}"
                        f"|prio={amb.priority}"
                        f"|pct={amb.progress_pct}"
                        f"|title={_sanitize_field(amb.title, 120)}"
                    )
                    emitted += 1
                    if emitted >= 4:
                        break

            rel_map = self._relationships.get(bot_guid)
            if rel_map:
                emitted = 0
                for rel in rel_map.values():
                    lines.append(
                        f"REL|peer={rel.peer_guid}"
                        f"|kind={_sanitize_field(rel.peer_kind, 24)}"
                        f"|fam={_format_pct(rel.familiarity)}"
                        f"|trust={_format_pct(rel.trust)}"
                        f"|friend={_format_pct(rel.friendship)}"
                        f"|shared={rel.shared_experiences}"
                    )
                    emitted += 1
                    if emitted >= 4:
                        break

            tx_map = self._tactics.get(bot_guid)
            if tx_map:
                emitted = 0
                for tx in tx_map.values():
                    cd_flag = 1 if tx.cooldown_until_ms > now_ms else 0
                    lines.append(
                        f"LEARN|ctx={_sanitize_field(tx.context_key, 96)}"
                        f"|ok={tx.success_count}"
                        f"|fail={tx.failure_count}"
                        f"|conf={_format_pct(tx.confidence)}"
                        f"|cd={cd_flag}"
                    )
                    emitted += 1
                    if emitted >= 4:
                        break

            return lines

    # -- Atomic JSON persistence --------------------------------------------

    def to_dict(self) -> Dict[str, Any]:
        with self._lock:
            return {
                "schema_version": _SCHEMA_VERSION,
                "next_memory_id": self._next_memory_id,
                "next_ambition_id": self._next_ambition_id,
                "profiles": {
                    str(bot_guid): {
                        **asdict(prof),
                        "autonomy": int(prof.autonomy),
                    }
                    for bot_guid, prof in self._profiles.items()
                },
                "relationships": {
                    str(bot_guid): {
                        str(peer_guid): asdict(rel)
                        for peer_guid, rel in peer_map.items()
                    }
                    for bot_guid, peer_map in self._relationships.items()
                },
                "memories": {
                    str(bot_guid): [
                        {
                            **asdict(mem),
                            "category": int(mem.category),
                            "provenance": int(mem.provenance),
                        }
                        for mem in q
                    ]
                    for bot_guid, q in self._memories.items()
                },
                "tactics": {
                    str(bot_guid): {
                        ctx_key: asdict(tx)
                        for ctx_key, tx in bot_map.items()
                    }
                    for bot_guid, bot_map in self._tactics.items()
                },
                "ambitions": {
                    str(bot_guid): [
                        {
                            **asdict(amb),
                            "horizon": int(amb.horizon),
                            "status": int(amb.status),
                        }
                        for amb in q
                    ]
                    for bot_guid, q in self._ambitions.items()
                },
            }

    def save_json(self, path: str | os.PathLike[str]) -> Path:
        """Atomically persist all brain state to JSON via temp file + ``os.replace``."""
        target = Path(path)
        target.parent.mkdir(parents=True, exist_ok=True)
        payload = json.dumps(self.to_dict(), indent=2, sort_keys=True)

        fd, tmp_name = tempfile.mkstemp(
            dir=str(target.parent),
            prefix=f".{target.name}.",
            suffix=".tmp",
        )
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as handle:
                handle.write(payload)
                handle.flush()
                os.fsync(handle.fileno())
            os.replace(tmp_name, target)
        except Exception:
            try:
                os.unlink(tmp_name)
            except OSError:
                pass
            raise
        return target

    @classmethod
    def load_json(cls, path: str | os.PathLike[str]) -> "LivingBrainRuntime":
        """Load persisted brain state from a JSON file written by ``save_json``."""
        raw = json.loads(Path(path).read_text(encoding="utf-8"))
        rt = cls()
        rt.load_dict(raw)
        return rt

    def load_dict(self, data: Dict[str, Any]) -> None:
        with self._lock:
            self.reset_all()
            self._next_memory_id = max(1, int(data.get("next_memory_id", 1)))
            self._next_ambition_id = max(1, int(data.get("next_ambition_id", 1)))

            for bot_str, pdata in data.get("profiles", {}).items():
                bot_guid = int(bot_str)
                pers = PersonalityVector(**pdata.get("personality", {})).clamp()
                needs = SimulatedNeeds(**pdata.get("needs", {})).clamp()
                self._profiles[bot_guid] = CompanionBrainProfile(
                    bot_guid=int(pdata.get("bot_guid", bot_guid)),
                    owner_guid=int(pdata.get("owner_guid", 0)),
                    autonomy=parse_autonomy_level(pdata.get("autonomy", AutonomyLevel.SEMI_AUTONOMOUS)),
                    mood=str(pdata.get("mood", "neutral")),
                    confidence=_clamp01(float(pdata.get("confidence", 0.60)), 0.60),
                    personality=pers,
                    needs=needs,
                    current_intention=str(pdata.get("current_intention", "")),
                    last_activity=str(pdata.get("last_activity", "")),
                    last_decision_reason=str(pdata.get("last_decision_reason", "")),
                    last_decision_ms=int(pdata.get("last_decision_ms", 0)),
                    last_reflection_ms=int(pdata.get("last_reflection_ms", 0)),
                    last_social_initiative_ms=int(pdata.get("last_social_initiative_ms", 0)),
                    updated_ms=int(pdata.get("updated_ms", 0)),
                )

            for bot_str, peer_dict in data.get("relationships", {}).items():
                bot_guid = int(bot_str)
                self._relationships[bot_guid] = {
                    int(peer_str): RelationshipState(**rdata)
                    for peer_str, rdata in peer_dict.items()
                }

            for bot_str, mem_list in data.get("memories", {}).items():
                bot_guid = int(bot_str)
                self._memories[bot_guid] = deque(
                    BrainMemoryEntry(
                        id=int(m["id"]),
                        bot_guid=int(m.get("bot_guid", bot_guid)),
                        peer_guid=int(m.get("peer_guid", 0)),
                        category=MemoryCategory(m.get("category", MemoryCategory.EPISODIC)),
                        provenance=MemoryProvenance(m.get("provenance", MemoryProvenance.VERIFIED_EVENT)),
                        confidence=_clamp01(float(m.get("confidence", 1.0)), 1.0),
                        importance=_clamp_int(int(m.get("importance", 2)), 1, 5),
                        summary=str(m.get("summary", "")),
                        tags=str(m.get("tags", "")),
                        created_ms=int(m.get("created_ms", 0)),
                        expires_ms=int(m.get("expires_ms", 0)),
                    )
                    for m in mem_list
                )

            for bot_str, tx_dict in data.get("tactics", {}).items():
                bot_guid = int(bot_str)
                self._tactics[bot_guid] = {
                    str(ctx_key): TacticalExperience(**tdata)
                    for ctx_key, tdata in tx_dict.items()
                }

            for bot_str, amb_list in data.get("ambitions", {}).items():
                bot_guid = int(bot_str)
                self._ambitions[bot_guid] = deque(
                    CompanionAmbition(
                        id=int(a["id"]),
                        bot_guid=int(a.get("bot_guid", bot_guid)),
                        horizon=AmbitionHorizon(a.get("horizon", AmbitionHorizon.SHORT_TERM)),
                        goal_type=str(a.get("goal_type", "")),
                        target_ref=str(a.get("target_ref", "")),
                        title=str(a.get("title", "")),
                        status=AmbitionStatus(a.get("status", AmbitionStatus.ACTIVE)),
                        priority=_clamp_int(int(a.get("priority", 50)), 0, 100),
                        progress_pct=_clamp_int(int(a.get("progress_pct", 0)), 0, 100),
                        failure_count=int(a.get("failure_count", 0)),
                        cooldown_until_ms=int(a.get("cooldown_until_ms", 0)),
                        resume_note=str(a.get("resume_note", "")),
                        updated_ms=int(a.get("updated_ms", 0)),
                    )
                    for a in amb_list
                )

    # -- Cleanup ------------------------------------------------------------

    def clear_bot(self, bot_guid: int) -> None:
        with self._lock:
            self._profiles.pop(bot_guid, None)
            self._relationships.pop(bot_guid, None)
            self._memories.pop(bot_guid, None)
            self._tactics.pop(bot_guid, None)
            self._ambitions.pop(bot_guid, None)

    def reset_all(self) -> None:
        with self._lock:
            self._profiles.clear()
            self._relationships.clear()
            self._memories.clear()
            self._tactics.clear()
            self._ambitions.clear()
            self._next_memory_id = 1
            self._next_ambition_id = 1
