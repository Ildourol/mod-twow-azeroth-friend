"""Clean-room plan & trace integrity checks for mod-twow-azeroth-friend.

Additive companion checks complementing friend_planlint.py and friend_tracecheck.py:
- Plan integrity: TooFarLegYd (120), ShortHopYd (8), OffFloorYd (1.5),
  StragglerDzYd (8), ArriveYd (3) / StalledArriveYd (6), prerequisite ordering,
  SHA-256 plan drift detection, and level-aware aggro reach estimation.
- Trace integrity: action ping-pong oscillation (A -> B -> A -> B),
  bounded-retry violation, and unpaired stuck <-> unstuck events.

Pure Python 3 standard library only; zero external dependencies.
"""

from __future__ import annotations

import hashlib
import json
import math
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Sequence, Tuple

OFF_FLOOR_YD = 1.5
SHORT_HOP_YD = 8.0
TOO_FAR_LEG_YD = 120.0
STRAGGLER_DZ_YD = 8.0
ARRIVE_YD = 3.0
STALLED_ARRIVE_YD = 6.0


@dataclass(frozen=True)
class IntegrityIssue:
    code: str
    severity: str  # "error" or "warn"
    index: int
    message: str
    detail: Dict[str, Any] = field(default_factory=dict)


def compute_plan_sha256(plan_obj: Any) -> str:
    """Return a deterministic canonical SHA-256 hex digest for a plan object."""
    canonical = json.dumps(plan_obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True)
    return hashlib.sha256(canonical.encode("utf-8")).hexdigest()


def check_plan_sha_drift(expected_sha: str, current_plan_obj: Any) -> Optional[IntegrityIssue]:
    """Detect if a plan changed after pre-flight validation."""
    actual = compute_plan_sha256(current_plan_obj)
    if expected_sha and actual != expected_sha:
        return IntegrityIssue(
            code="plan_sha_drift",
            severity="error",
            index=-1,
            message="Plan content changed after validation (SHA-256 mismatch).",
            detail={"expected": expected_sha, "actual": actual},
        )
    return None


def compute_aggro_reach(detection_yd: float, mob_level: int, party_level: int, aggro_rate: float = 1.0) -> float:
    """Level-difference aggro reach estimate matching standard WoW rules."""
    if detection_yd < 1.0 or aggro_rate <= 0.0:
        return 0.0
    diff = max(party_level - mob_level, -25)
    reach = detection_yd - float(diff)
    return max(reach, min(detection_yd, 5.0)) * aggro_rate


def check_plan_integrity(
    steps: Sequence[Dict[str, Any]],
    *,
    expected_sha: Optional[str] = None,
    too_far_leg_yd: float = TOO_FAR_LEG_YD,
    short_hop_yd: float = SHORT_HOP_YD,
    off_floor_yd: float = OFF_FLOOR_YD,
    straggler_dz_yd: float = STRAGGLER_DZ_YD,
) -> List[IntegrityIssue]:
    """Validate structural geometry and prerequisite ordering across plan steps."""
    issues: List[IntegrityIssue] = []
    if expected_sha:
        drift = check_plan_sha_drift(expected_sha, list(steps))
        if drift is not None:
            issues.append(drift)

    produced_tokens = set()
    prev_pos: Optional[Tuple[float, float, float]] = None

    for idx, step in enumerate(steps):
        if not isinstance(step, dict):
            continue

        # Prerequisite ordering: every required token must be produced earlier.
        for req in step.get("requires", ()) or ():
            if req not in produced_tokens:
                issues.append(IntegrityIssue(
                    code="prerequisite_order",
                    severity="error",
                    index=idx,
                    message=f"Step requires '{req}' before any earlier step produces it.",
                    detail={"required": req},
                ))
        for prod in step.get("produces", ()) or ():
            produced_tokens.add(prod)

        # Geometry checks when coordinates are present.
        if step.get("floor_dz") is not None and abs(float(step["floor_dz"])) > off_floor_yd:
            issues.append(IntegrityIssue(
                code="off_floor",
                severity="warn",
                index=idx,
                message=f"Step waypoint is {float(step['floor_dz']):.2f} yd off floor (> {off_floor_yd:.1f} yd).",
                detail={"floor_dz": float(step["floor_dz"])},
            ))

        if step.get("straggler_dz") is not None and abs(float(step["straggler_dz"])) > straggler_dz_yd:
            issues.append(IntegrityIssue(
                code="straggler_dz",
                severity="warn",
                index=idx,
                message=f"Vertical gap {float(step['straggler_dz']):.2f} yd exceeds straggler limit ({straggler_dz_yd:.1f} yd).",
                detail={"straggler_dz": float(step["straggler_dz"])},
            ))

        if all(k in step and step[k] is not None for k in ("x", "y")):
            x = float(step["x"])
            y = float(step["y"])
            z = float(step.get("z", 0.0) or 0.0)
            if prev_pos is not None:
                dist = math.sqrt((x - prev_pos[0]) ** 2 + (y - prev_pos[1]) ** 2 + (z - prev_pos[2]) ** 2)
                if dist > too_far_leg_yd:
                    issues.append(IntegrityIssue(
                        code="too_far_leg",
                        severity="error",
                        index=idx,
                        message=f"Leg length {dist:.1f} yd exceeds max {too_far_leg_yd:.1f} yd.",
                        detail={"distance_yd": dist},
                    ))
                elif 0.0 < dist < short_hop_yd:
                    issues.append(IntegrityIssue(
                        code="short_hop",
                        severity="warn",
                        index=idx,
                        message=f"Leg length {dist:.1f} yd is shorter than {short_hop_yd:.1f} yd.",
                        detail={"distance_yd": dist},
                    ))
            prev_pos = (x, y, z)

    return issues


def check_action_ping_pong(events: Sequence[Dict[str, Any]], *, min_cycles: int = 2) -> List[IntegrityIssue]:
    """Detect A -> B -> A -> B oscillation across sequential decision/action events."""
    issues: List[IntegrityIssue] = []
    actions: List[Tuple[int, str]] = []
    for idx, ev in enumerate(events):
        if not isinstance(ev, dict):
            continue
        act = str(ev.get("action") or "").strip()
        if act:
            actions.append((idx, act))

    needed = max(4, min_cycles * 2)
    i = 0
    while i + needed <= len(actions):
        a = actions[i][1]
        b = actions[i + 1][1]
        if a != b and all(actions[i + k][1] == (a if k % 2 == 0 else b) for k in range(needed)):
            issues.append(IntegrityIssue(
                code="action_ping_pong",
                severity="warn",
                index=actions[i][0],
                message=f"Detected ping-pong loop between '{a}' and '{b}' ({min_cycles} cycles).",
                detail={"a": a, "b": b, "cycles": min_cycles},
            ))
            i += needed
        else:
            i += 1
    return issues


def check_bounded_retries(events: Sequence[Dict[str, Any]], *, max_retries: int = 3) -> List[IntegrityIssue]:
    """Detect consecutive identical failure retries exceeding max_retries."""
    issues: List[IntegrityIssue] = []
    last_key: Optional[Tuple[str, str]] = None
    streak = 0
    streak_start = 0

    for idx, ev in enumerate(events):
        if not isinstance(ev, dict):
            continue
        ok = ev.get("ok", True)
        act = str(ev.get("action") or "").strip()
        target = str(ev.get("target") or "").strip()
        key = (act, target)
        if not ok and act:
            if key == last_key:
                streak += 1
            else:
                last_key = key
                streak = 1
                streak_start = idx
            if streak == max_retries + 1:
                issues.append(IntegrityIssue(
                    code="bounded_retry_exceeded",
                    severity="error",
                    index=streak_start,
                    message=f"Action '{act}' failed > {max_retries} consecutive times on target '{target}'.",
                    detail={"action": act, "target": target, "failures": streak},
                ))
        else:
            last_key = None
            streak = 0
    return issues


def check_stuck_unstuck_pairing(events: Sequence[Dict[str, Any]]) -> List[IntegrityIssue]:
    """Verify every 'stuck' event is followed by a matching 'unstuck' event."""
    issues: List[IntegrityIssue] = []
    open_stuck: Optional[int] = None
    for idx, ev in enumerate(events):
        if not isinstance(ev, dict):
            continue
        kind = str(ev.get("kind") or ev.get("k") or "").strip().lower()
        if kind == "stuck":
            if open_stuck is not None:
                issues.append(IntegrityIssue(
                    code="unpaired_stuck",
                    severity="warn",
                    index=open_stuck,
                    message="Subsequent 'stuck' event occurred before prior 'stuck' recovered.",
                ))
            open_stuck = idx
        elif kind == "unstuck":
            if open_stuck is None:
                issues.append(IntegrityIssue(
                    code="orphan_unstuck",
                    severity="warn",
                    index=idx,
                    message="Received 'unstuck' event without an active 'stuck' event.",
                ))
            open_stuck = None

    if open_stuck is not None:
        issues.append(IntegrityIssue(
            code="unpaired_stuck",
            severity="error",
            index=open_stuck,
            message="Trace ended with an unresolved 'stuck' event.",
        ))
    return issues
