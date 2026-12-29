"""Deterministic zero-token local drive model for AzerothFriend bots.

Pure Python 3 standard library module with no external dependencies.
"""

from __future__ import annotations

from dataclasses import dataclass
import math
from typing import Any, Optional

_MASK64 = (1 << 64) - 1

_DRIVE_FIELDS = (
    "progression",
    "wealth",
    "pvp",
    "pve_group",
    "social_guild",
    "chill_explore",
)

# Light WoW class ID nudges (1=Warrior, 2=Paladin, 3=Hunter, 4=Rogue, 5=Priest,
# 7=Shaman, 8=Mage, 9=Warlock, 11=Druid).
_CLASS_NUDGES: dict[int, dict[str, float]] = {
    1: {"pve_group": 0.12, "pvp": 0.08},
    2: {"pve_group": 0.14, "social_guild": 0.08},
    3: {"progression": 0.10, "chill_explore": 0.08, "pvp": 0.06},
    4: {"pvp": 0.16, "wealth": 0.08},
    5: {"pve_group": 0.16, "social_guild": 0.08},
    7: {"pve_group": 0.10, "pvp": 0.08, "chill_explore": 0.06},
    8: {"progression": 0.10, "wealth": 0.08, "pvp": 0.06},
    9: {"pvp": 0.10, "progression": 0.08, "wealth": 0.06},
    11: {"chill_explore": 0.12, "pve_group": 0.10, "social_guild": 0.05},
}

_OUTCOME_DELTAS: dict[str, dict[str, float]] = {
    "level_up": {"progression": 0.08, "pve_group": 0.02},
    "quest_complete": {"progression": 0.05, "chill_explore": 0.02},
    "death": {"chill_explore": 0.03, "progression": -0.02},
    "wipe": {"chill_explore": 0.04, "social_guild": 0.02, "pve_group": -0.03},
    "pvp_win": {"pvp": 0.09},
    "pvp_loss": {"pvp": -0.03, "progression": 0.03},
    "dungeon_clear": {"pve_group": 0.09, "social_guild": 0.03},
    "raid_clear": {"pve_group": 0.12, "social_guild": 0.04},
    "ah_sale": {"wealth": 0.08},
    "ah_buy": {"wealth": 0.03, "progression": 0.02},
    "gold_gain": {"wealth": 0.05},
    "gather": {"wealth": 0.05, "chill_explore": 0.03},
    "social_chat": {"social_guild": 0.06},
    "guild_event": {"social_guild": 0.09, "pve_group": 0.03},
    "explore_zone": {"chill_explore": 0.08},
    "loot_upgrade": {"progression": 0.05, "pve_group": 0.03},
    "rest": {"chill_explore": 0.03},
}

_DOMINANT_TO_INTENT: dict[str, str] = {
    "progression": "quest",
    "wealth": "gather",
    "pvp": "battleground",
    "pve_group": "dungeon",
    "social_guild": "social",
    "chill_explore": "explore",
}

_DOMINANT_TO_STANCE: dict[str, str] = {
    "progression": "balanced",
    "wealth": "economic",
    "pvp": "pvp_focused",
    "pve_group": "aggressive",
    "social_guild": "social",
    "chill_explore": "cautious",
}

_ARCHETYPES = (
    "steady_adventurer",
    "auction_hustler",
    "bg_skirmisher",
    "dungeon_runner",
    "guild_socialite",
    "lore_wanderer",
)

_SPEECH_STYLES = (
    "concise",
    "friendly",
    "dry_humor",
    "enthusiastic",
    "reserved",
)


def splitmix64(x: int) -> int:
    """Return a deterministic 64-bit SplitMix64 hash of integer x."""
    z = (int(x) + 0x9E3779B97F4A7C15) & _MASK64
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & _MASK64
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & _MASK64
    return (z ^ (z >> 31)) & _MASK64


def _unit_float(seed: int) -> float:
    return (splitmix64(seed) >> 11) / float(1 << 53)


def _safe_float(value: Any, default: float = 0.0) -> float:
    if isinstance(value, bool):
        return default
    try:
        parsed = float(value)
    except (TypeError, ValueError):
        return default
    return parsed if math.isfinite(parsed) else default


@dataclass
class DriveVector:
    """Normalized 6-axis motivation vector for a bot persona."""

    progression: float = 0.0
    wealth: float = 0.0
    pvp: float = 0.0
    pve_group: float = 0.0
    social_guild: float = 0.0
    chill_explore: float = 0.0

    def normalize(self) -> DriveVector:
        """Return a new DriveVector with non-negative values summing to 1.0."""
        vals = [max(0.0, _safe_float(getattr(self, name), 0.0)) for name in _DRIVE_FIELDS]
        total = sum(vals)
        if total <= 0.0 or not math.isfinite(total):
            uniform = 1.0 / len(_DRIVE_FIELDS)
            return DriveVector(*(uniform for _ in _DRIVE_FIELDS))
        return DriveVector(*(v / total for v in vals))

    def to_dict(self) -> dict[str, float]:
        """Serialize all 6 drive axes to a plain dictionary."""
        return {name: float(getattr(self, name)) for name in _DRIVE_FIELDS}

    @classmethod
    def from_dict(cls, data: dict[str, Any]) -> DriveVector:
        """Construct a DriveVector from a dictionary, defaulting missing axes to 0.0."""
        if not isinstance(data, dict):
            return cls().normalize()
        return cls(**{name: _safe_float(data.get(name), 0.0) for name in _DRIVE_FIELDS})

    def dominant(self) -> str:
        """Return the name of the highest-weight drive axis."""
        return max(_DRIVE_FIELDS, key=lambda name: _safe_float(getattr(self, name), 0.0))


def initial_drives_for(bot_guid: int, player_class: int = 0, level: int = 1) -> DriveVector:
    """Deterministically generate initial normalized drives for a bot."""
    base_seed = splitmix64(bot_guid ^ (int(player_class) << 16) ^ (int(level) << 24))
    raw: dict[str, float] = {}
    for idx, name in enumerate(_DRIVE_FIELDS):
        raw[name] = 0.25 + _unit_float(base_seed + idx * 0x9E3779B97F4A7C15)

    for name, bonus in _CLASS_NUDGES.get(int(player_class), {}).items():
        raw[name] += bonus

    lvl = max(1, int(level))
    if lvl >= 60:
        raw["progression"] *= 0.45
        raw["pve_group"] += 0.12
        raw["wealth"] += 0.08
    elif lvl <= 15:
        raw["progression"] += 0.15

    return DriveVector(**raw).normalize()


def apply_observed_outcome(
    drives: DriveVector,
    kind: str,
    magnitude: float = 1.0,
) -> DriveVector:
    """Apply an observed gameplay outcome to a DriveVector and return a normalized copy."""
    mag = _safe_float(magnitude, 0.0)
    deltas = _OUTCOME_DELTAS.get(str(kind or "").strip().lower())
    if not deltas or mag <= 0.0:
        return drives.normalize()

    updated = drives.to_dict()
    for name, delta in deltas.items():
        updated[name] = max(0.01, updated.get(name, 0.0) + delta * mag)
    return DriveVector.from_dict(updated).normalize()


def derive_life_arc(drives: DriveVector, level: int, xp_locked: bool = False) -> str:
    """Derive a concise life-arc label from drives, level, and XP-lock state."""
    lvl = max(1, int(level))
    norm = drives.normalize()
    dom = norm.dominant()

    if xp_locked and lvl < 60:
        return "twink_specialist"
    if lvl >= 60:
        if dom == "pve_group":
            return "raider"
        if dom == "pvp":
            return "gladiator"
        if dom == "wealth":
            return "merchant"
        if dom == "social_guild":
            return "social_pillar"
        if dom == "chill_explore":
            return "wanderer"
        return "endgame_adventurer"
    if dom == "pvp":
        return "skirmisher"
    if dom == "pve_group":
        return "dungeon_delver"
    if dom == "wealth":
        return "artisan"
    if dom == "social_guild":
        return "community_regular"
    if dom == "chill_explore":
        return "explorer"
    return "leveler"


def desired_twink_bracket(level: int, drives: DriveVector, enabled: bool = True) -> int:
    """Return desired PvP twink bracket cap (19, 29, 39, 49) or 0 if not twinking."""
    if not enabled:
        return 0
    lvl = int(level)
    if lvl <= 0 or lvl >= 50:
        return 0
    norm = drives.normalize()
    if norm.pvp < 0.28 and norm.dominant() != "pvp":
        return 0
    for cap in (19, 29, 39, 49):
        if lvl <= cap:
            return cap
    return 0


def build_synthetic_profile(bot_guid: int, player_class: int = 0, team: int = 0) -> dict[str, Any]:
    """Build a deterministic synthetic persona profile without LLM calls."""
    seed = splitmix64(int(bot_guid) ^ (int(player_class) << 12) ^ (int(team) << 20))
    drives = initial_drives_for(bot_guid, player_class=player_class, level=1)
    dom = drives.dominant()
    dom_idx = _DRIVE_FIELDS.index(dom)

    start_hour = int(splitmix64(seed + 1) % 24)
    duration = 4 + int(splitmix64(seed + 2) % 9)  # 4..12 active hours
    end_hour = (start_hour + duration) % 24
    speech_style = _SPEECH_STYLES[int(splitmix64(seed + 3) % len(_SPEECH_STYLES))]

    return {
        "bot_guid": int(bot_guid),
        "player_class": int(player_class),
        "team": int(team),
        "archetype": _ARCHETYPES[dom_idx],
        "drives": drives.to_dict(),
        "life_arc": derive_life_arc(drives, level=1, xp_locked=False),
        "speech_style": speech_style,
        "schedule": {
            "start_hour_utc": start_hour,
            "end_hour_utc": end_hour,
        },
        "synthetic": True,
    }


def is_within_active_schedule(persona: dict[str, Any], utc_hour: int) -> bool:
    """Return True if utc_hour falls inside persona's active schedule window.

    Correctly handles wrap-around windows such as 22:00 -> 06:00 UTC.
    """
    if not isinstance(persona, dict):
        return True
    sched = persona.get("schedule") if isinstance(persona.get("schedule"), dict) else persona
    start = sched.get("start_hour_utc", sched.get("active_start_hour"))
    end = sched.get("end_hour_utc", sched.get("active_end_hour"))
    if start is None or end is None:
        return True

    s = int(start) % 24
    e = int(end) % 24
    h = int(utc_hour) % 24

    if s == e:
        return True
    if s < e:
        return s <= h < e
    # Wrap-around window (e.g., 22 -> 6)
    return h >= s or h < e


def _resolve_drives(bot_info: dict[str, Any], state: dict[str, Any]) -> DriveVector:
    raw = state.get("drives") or bot_info.get("drives")
    if isinstance(raw, DriveVector):
        return raw.normalize()
    if isinstance(raw, dict):
        return DriveVector.from_dict(raw).normalize()
    return initial_drives_for(
        int(bot_info.get("guid", bot_info.get("bot_guid", 0)) or 0),
        int(bot_info.get("class", bot_info.get("player_class", 0)) or 0),
        int(state.get("level", bot_info.get("level", 1)) or 1),
    )


def build_local_drive_plan(
    bot_info: dict[str, Any],
    state: dict[str, Any],
    event: Optional[dict[str, Any]] = None,
    reason: str = "local_drive",
) -> dict[str, Any]:
    """Produce a zero-token, fail-open local drive decision."""
    info = bot_info if isinstance(bot_info, dict) else {}
    st = state if isinstance(state, dict) else {}
    ev = event if isinstance(event, dict) else {}

    drives = _resolve_drives(info, st)
    level = max(1, int(st.get("level", info.get("level", 1)) or 1))
    dom = drives.dominant()

    hp_pct = _safe_float(st.get("hp_pct", st.get("health_pct", 100.0)), 100.0)
    in_combat = bool(st.get("in_combat", False))
    event_kind = str(ev.get("kind", "") or "").strip().lower()

    if hp_pct < 30.0 and not in_combat:
        intent = "rest"
        stance = "cautious"
    elif in_combat or event_kind == "combat_enter":
        intent = "continue"
        stance = "aggressive" if drives.pvp >= 0.30 or drives.pve_group >= 0.30 else "balanced"
    elif event_kind in ("player_command", "whisper", "guild_message"):
        intent = "social"
        stance = "social"
    elif event_kind in ("ah_errand", "mail_received"):
        intent = "ah_errand"
        stance = "economic"
    else:
        intent = _DOMINANT_TO_INTENT.get(dom, "continue")
        if intent == "raid" and level < 60:
            intent = "dungeon"
        if intent == "dungeon" and level < 15:
            intent = "quest"
        if intent == "battleground" and level < 10:
            intent = "quest"
        stance = _DOMINANT_TO_STANCE.get(dom, "balanced")

    return {
        "mode": "local_drive",
        "intent": intent,
        "stance": stance,
        "tactics": {
            "dominant_drive": dom,
            "life_arc": derive_life_arc(drives, level=level, xp_locked=bool(st.get("xp_locked", False))),
            "in_combat": in_combat,
        },
        "confidence": 1.0,
        "reason": str(reason or "local_drive"),
        "actions": [],
    }
