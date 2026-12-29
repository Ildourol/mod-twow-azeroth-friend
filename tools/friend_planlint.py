"""Deterministic offline plan linter over available LiveState & plan data.

Only checks properties that can be computed deterministically from the
validated plan steps and LiveStateCache snapshot:
- `map_mismatch`: `move_to` specifies `map`/`map_id` different from `state["map_id"]`
- `oob`: `move_to` target > 500y from bot's current `(pos_x, pos_y)`
- `short_hop`: consecutive `move_to` steps < 8y apart (or first < 5y from bot)
- `aggro_margin`: autonomous `move_to` target within 8y of a nearby hostile/neutral
  creature in `state["environment"]["nearby"]` that has coordinates

Does NOT claim navmesh floor/edge/ledge/LOS raycast checks (not available in Python).
Never blocks `owner_command` or `player_command` authority for tactical heuristics.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Sequence

try:
    from . import friend_integrity_checks as _integrity
except ImportError:
    import friend_integrity_checks as _integrity

SHORT_HOP_YD = 8.0
SAME_SPOT_YD = 5.0
AGGRO_MARGIN_YD = 8.0
MAX_MOVE_DIST_YD = 500.0


@dataclass(frozen=True)
class LintIssue:
    code: str
    severity: str  # "error" or "warn"
    step_index: int
    message: str
    detail: Dict[str, Any] = field(default_factory=dict)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "code": self.code,
            "severity": self.severity,
            "step_index": self.step_index,
            "message": self.message,
            "detail": dict(self.detail),
        }


def has_errors(issues: Sequence[LintIssue]) -> bool:
    """Return True if any issue has severity == 'error'."""
    return any(issue.severity == "error" for issue in issues)


def _is_hostile_nearby(unit: Dict[str, Any]) -> bool:
    if unit.get("hostile") is True:
        return True
    if unit.get("friendly") is True:
        return False
    utype = str(unit.get("type", "")).strip().lower()
    if utype in ("player", "party", "pet", "friendly"):
        return False
    return utype in ("creature", "mob", "npc", "hostile", "enemy")


def lint_plan(
    steps: Sequence[Dict[str, Any]],
    state: Optional[Dict[str, Any]],
    *,
    authority: str = "autonomous",
    expected_sha: Optional[str] = None,
    short_hop_yd: float = SHORT_HOP_YD,
    same_spot_yd: float = SAME_SPOT_YD,
    aggro_margin_yd: float = AGGRO_MARGIN_YD,
    max_move_dist_yd: float = MAX_MOVE_DIST_YD,
) -> List[LintIssue]:
    """Run deterministic lint checks on validated plan steps against LiveState."""
    issues: List[LintIssue] = []
    if expected_sha:
        drift = _integrity.check_plan_sha_drift(expected_sha, list(steps))
        if drift is not None:
            issues.append(
                LintIssue(
                    code=drift.code,
                    severity=drift.severity,
                    step_index=drift.index,
                    message=drift.message,
                    detail=dict(drift.detail),
                )
            )
    state = state or {}
    bot_map = state.get("map_id")
    bot_x = state.get("pos_x")
    bot_y = state.get("pos_y")
    bot_level: Optional[int] = None
    if state.get("level") is not None:
        try:
            bot_level = int(state["level"])
        except (ValueError, TypeError):
            bot_level = None
    env = state.get("environment") if isinstance(state.get("environment"), dict) else {}
    nearby = env.get("nearby") or []
    vitals = state.get("vitals") if isinstance(state.get("vitals"), dict) else {}

    is_dead = (
        state.get("is_dead") is True
        or state.get("is_alive") is False
        or vitals.get("is_dead") is True
        or vitals.get("alive") is False
    )
    in_combat = (state.get("in_combat") is True or vitals.get("in_combat") is True)
    is_flying = (state.get("is_flying") is True or vitals.get("flying") is True)
    mounted_val = state.get("is_mounted") if "is_mounted" in state else vitals.get("mounted")
    is_not_mounted = mounted_val is False
    master_info = env.get("master") if isinstance(env.get("master"), dict) else None
    master_has_no_target = bool(
        master_info is not None and "target_guid" in master_info and not master_info.get("target_guid")
    )

    prev_move_xy: Optional[tuple[float, float]] = None
    if bot_x is not None and bot_y is not None:
        try:
            prev_move_xy = (float(bot_x), float(bot_y))
        except (ValueError, TypeError):
            prev_move_xy = None

    for idx, step in enumerate(steps):
        action = str(step.get("action", "")).strip().lower()
        params = step.get("params") or {}

        if is_dead and action not in ("release", "revive", "wait"):
            issues.append(
                LintIssue(
                    code="precondition_dead",
                    severity="error",
                    step_index=idx,
                    message=f"{action} cannot run while bot is dead",
                    detail={"action": action},
                )
            )
        if in_combat and action in ("eat_drink", "food", "drink", "rebuff", "mount", "disenchant", "ah_sell", "ah_buy"):
            issues.append(
                LintIssue(
                    code="precondition_combat",
                    severity="error",
                    step_index=idx,
                    message=f"{action} cannot run while bot is in combat",
                    detail={"action": action},
                )
            )
        if is_not_mounted and action == "dismount":
            issues.append(
                LintIssue(
                    code="precondition_not_mounted",
                    severity="error",
                    step_index=idx,
                    message="dismount cannot run when bot is not mounted",
                    detail={"action": action},
                )
            )
        if is_flying and action in (
            "follow", "stay", "stop", "come", "guard", "free", "flee",
            "attack", "attack_my_target", "pull", "pull_back", "rebuff",
        ):
            issues.append(
                LintIssue(
                    code="precondition_flying",
                    severity="error",
                    step_index=idx,
                    message=f"{action} cannot run while bot is flying",
                    detail={"action": action},
                )
            )
        if master_has_no_target and (
            action == "attack_my_target"
            or (action == "attack" and params.get("master_target") is True and not params.get("guid"))
        ):
            issues.append(
                LintIssue(
                    code="precondition_no_target",
                    severity="error",
                    step_index=idx,
                    message=f"{action} requires master to have an active target",
                    detail={"action": action},
                )
            )

        if action == "move_hop":
            nav = env.get("nav") if isinstance(env.get("nav"), dict) else None
            step_epoch = params.get("nav_epoch")
            step_cid = str(params.get("candidate_id", "")).strip()
            if nav is not None and nav.get("nav_epoch"):
                if step_epoch != nav.get("nav_epoch"):
                    issues.append(
                        LintIssue(
                            code="hop_stale_epoch",
                            severity="error",
                            step_index=idx,
                            message=f"move_hop nav_epoch {step_epoch} != current nav_epoch {nav.get('nav_epoch')}",
                            detail={"step_epoch": step_epoch, "nav_epoch": nav.get("nav_epoch")},
                        )
                    )
                else:
                    matched = None
                    for c in nav.get("candidates") or []:
                        if isinstance(c, dict) and c.get("candidate_id") == step_cid:
                            matched = c
                            break
                    if matched is None:
                        issues.append(
                            LintIssue(
                                code="hop_unknown_candidate",
                                severity="error",
                                step_index=idx,
                                message=f"move_hop candidate_id '{step_cid}' not in current nav candidates",
                                detail={"candidate_id": step_cid},
                            )
                        )
                    elif matched.get("temporarily_blocked") or not matched.get("can_move") or not matched.get("reachable"):
                        issues.append(
                            LintIssue(
                                code="hop_blocked",
                                severity="error",
                                step_index=idx,
                                message=f"move_hop candidate '{step_cid}' is unreachable or temporarily blocked",
                                detail={"candidate_id": step_cid},
                            )
                        )
            continue

        if action != "move_to":
            continue

        # 1. Map mismatch
        step_map = params.get("map_id", params.get("map"))
        if step_map is not None and bot_map is not None:
            try:
                if int(step_map) != int(bot_map):
                    issues.append(
                        LintIssue(
                            code="map_mismatch",
                            severity="error",
                            step_index=idx,
                            message=f"move_to map {int(step_map)} != bot map {int(bot_map)}",
                            detail={"step_map": int(step_map), "bot_map": int(bot_map)},
                        )
                    )
            except (ValueError, TypeError):
                pass

        tx_raw = params.get("x")
        ty_raw = params.get("y")
        if tx_raw is None or ty_raw is None:
            continue
        try:
            tx, ty = float(tx_raw), float(ty_raw)
        except (ValueError, TypeError):
            continue

        # 2. Out-of-bounds (>500y from bot's current position)
        if bot_x is not None and bot_y is not None:
            try:
                dist_from_bot = math.hypot(tx - float(bot_x), ty - float(bot_y))
                if dist_from_bot > max_move_dist_yd:
                    issues.append(
                        LintIssue(
                            code="oob",
                            severity="error",
                            step_index=idx,
                            message=f"move_to ({tx:.1f}, {ty:.1f}) is {dist_from_bot:.1f}y away (>{max_move_dist_yd:.0f}y)",
                            detail={"distance": round(dist_from_bot, 2)},
                        )
                    )
            except (ValueError, TypeError):
                pass

        # 3. Short hop
        if prev_move_xy is not None:
            hop = math.hypot(tx - prev_move_xy[0], ty - prev_move_xy[1])
            threshold = same_spot_yd if idx == 0 else short_hop_yd
            if hop < threshold:
                issues.append(
                    LintIssue(
                        code="short_hop",
                        severity="warn",
                        step_index=idx,
                        message=f"short_hop move_to ({hop:.1f}y < {threshold:.1f}y)",
                        detail={"distance": round(hop, 2), "threshold": threshold},
                    )
                )
        prev_move_xy = (tx, ty)

        # 4. Aggro margin (only for autonomous moves, never blocks owner_command)
        if authority == "autonomous" and isinstance(nearby, list):
            for unit in nearby:
                if not isinstance(unit, dict) or not _is_hostile_nearby(unit):
                    continue
                ux_raw = unit.get("x")
                uy_raw = unit.get("y")
                if ux_raw is None or uy_raw is None:
                    continue
                try:
                    ux, uy = float(ux_raw), float(uy_raw)
                except (ValueError, TypeError):
                    continue
                dist_to_mob = math.hypot(tx - ux, ty - uy)
                effective_margin = aggro_margin_yd
                mob_level_raw = unit.get("level")
                if bot_level is not None and mob_level_raw is not None:
                    try:
                        mob_level = int(mob_level_raw)
                        det_raw = unit.get("detection_yd")
                        det_yd = 20.0 if det_raw is None else float(det_raw)
                        effective_margin = max(
                            aggro_margin_yd,
                            _integrity.compute_aggro_reach(det_yd, mob_level, bot_level),
                        )
                    except (ValueError, TypeError):
                        effective_margin = aggro_margin_yd
                if dist_to_mob < effective_margin:
                    level_diff = int(unit.get("level_diff", 0) or 0)
                    severity = "error" if level_diff >= 3 else "warn"
                    issues.append(
                        LintIssue(
                            code="aggro_margin",
                            severity=severity,
                            step_index=idx,
                            message=(
                                f"move_to ({tx:.1f}, {ty:.1f}) is {dist_to_mob:.1f}y from "
                                f"{unit.get('name', 'hostile')} (level_diff={level_diff})"
                            ),
                            detail={
                                "distance": round(dist_to_mob, 2),
                                "unit": str(unit.get("name", "")),
                                "level_diff": level_diff,
                                "threshold": round(effective_margin, 2),
                            },
                        )
                    )
                    break

    norm_steps: List[Dict[str, Any]] = []
    for step in steps:
        if not isinstance(step, dict):
            norm_steps.append({})
            continue
        params = step.get("params") if isinstance(step.get("params"), dict) else {}
        if params:
            merged = dict(step)
            for key in ("x", "y", "z", "floor_dz", "straggler_dz", "requires", "produces"):
                if merged.get(key) is None and params.get(key) is not None:
                    merged[key] = params[key]
            norm_steps.append(merged)
        else:
            norm_steps.append(step)

    _integ_codes = ("prerequisite_order", "off_floor", "straggler_dz", "too_far_leg")
    for integ_issue in _integrity.check_plan_integrity(norm_steps):
        if integ_issue.code not in _integ_codes:
            continue
        issues.append(
            LintIssue(
                code=integ_issue.code,
                severity=integ_issue.severity,
                step_index=integ_issue.index,
                message=integ_issue.message,
                detail=dict(integ_issue.detail),
            )
        )

    return issues
