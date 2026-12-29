"""Deterministic offline scorer for bt-trace v1 JSONL logs.

Produces explicit `pass`, `fail`, or `na` verdicts for each check. Checks whose
required runtime capability is absent in the trace header `caps` (such as
`facing`, `threat`, or `walks` when not supported) always yield `na` rather than
fabricating false passes or failures.
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence

try:
    from . import friend_integrity_checks as _integrity
except ImportError:
    import friend_integrity_checks as _integrity

STUCK_MOVED_YD = 1.0
FOLLOW_DIST_YD = 10.0

DEFAULT_THRESHOLDS: Dict[str, Any] = {
    "stuck_seconds": 12.0,
    "feed_stall_seconds": 6.0,
    "order_refusal_warn": 1,
    "idle_share_max": 0.70,
    "deaths_max": 0,
    "facing_hold_seconds": 2.0,
    "facing_degrees": 90.0,
    "melee_yards": 6.0,
    "threat_off_tank_seconds": 4.0,
}


def _record_kind(rec: Dict[str, Any]) -> Any:
    return rec.get("kind") or rec.get("k")


def _parse_caps(raw_caps: Any) -> Dict[str, bool]:
    if isinstance(raw_caps, dict):
        return {str(k): bool(v) for k, v in raw_caps.items()}
    if isinstance(raw_caps, (list, tuple, set)):
        return {str(k): True for k in raw_caps}
    return {}


def _bot_no_pos(bot: Dict[str, Any]) -> bool:
    return bool(bot.get("no_pos") or bot.get("np")) or bot.get("x") is None or bot.get("y") is None


def _bot_hp_pct(bot: Dict[str, Any]) -> Optional[float]:
    if bot.get("mhp") is not None:
        mhp = float(bot.get("mhp") or 0.0)
        if mhp > 0:
            return 100.0 * float(bot.get("hp", 0) or 0) / mhp
    if bot.get("hp") is not None:
        return float(bot["hp"])
    return None


def _bot_pow_pct(bot: Dict[str, Any]) -> Optional[float]:
    if bot.get("mpw") is not None:
        mpw = float(bot.get("mpw") or 0.0)
        if mpw > 0:
            return 100.0 * float(bot.get("pw", 0) or 0) / mpw
        return 100.0
    if bot.get("pow") is not None:
        return float(bot["pow"])
    if bot.get("pw") is not None:
        return float(bot["pw"])
    return None


def _bot_alive(bot: Dict[str, Any]) -> bool:
    if "alive" in bot:
        return bool(bot["alive"])
    if "al" in bot:
        return bool(bot["al"])
    hp = _bot_hp_pct(bot)
    return True if hp is None else hp > 0


def _bot_combat(bot: Dict[str, Any]) -> bool:
    if "combat" in bot:
        return bool(bot["combat"])
    if "cb" in bot:
        return bool(bot["cb"])
    return False


def _bot_moving(bot: Dict[str, Any]) -> Optional[bool]:
    if "moving" in bot:
        return bool(bot["moving"])
    if "mv" in bot:
        return bool(bot["mv"])
    return None


def _bot_facing(bot: Dict[str, Any]) -> Optional[float]:
    if bot.get("fa") is not None:
        return float(bot["fa"])
    if bot.get("facing") is not None:
        return float(bot["facing"])
    return None


def _event_data(ev: Dict[str, Any]) -> Dict[str, Any]:
    data = ev.get("data")
    return data if isinstance(data, dict) else ev


def _is_refusal_event(ev: Dict[str, Any]) -> bool:
    name = ev.get("ev")
    if name in ("order_refused", "plan_lint_reject", "plan_rejected", "refusal"):
        return True
    if name == "order":
        return str(_event_data(ev).get("reply", "")) == "err"
    return False


class StuckDetector:
    """Frame-by-frame stuck detector matching turtle-agent's walk/follow heuristic."""

    def __init__(self, seconds: float = 12.0) -> None:
        self.limit_ms = max(1000, int(float(seconds) * 1000))
        self.walking = False
        self._track: Dict[str, Dict[str, Any]] = {}

    def set_walking(self, on: bool) -> None:
        self.walking = bool(on)

    def feed(self, frame: Dict[str, Any]) -> List[Dict[str, Any]]:
        bots = frame.get("bots") or []
        t_ms = int(frame.get("t", 0))
        lead = None
        for bot in bots:
            if bot.get("lead") and not _bot_no_pos(bot):
                lead = bot
                break

        events: List[Dict[str, Any]] = []
        for bot in bots:
            guid = str(bot.get("g", ""))
            no_pos = _bot_no_pos(bot)
            x = float(bot.get("x", 0.0) or 0.0)
            y = float(bot.get("y", 0.0) or 0.0)
            z = float(bot.get("z", 0.0) or 0.0)
            dist_lead = 0.0
            if lead is not None and not bot.get("lead") and not no_pos:
                dist_lead = math.hypot(x - float(lead["x"]), y - float(lead["y"]))

            expected = (
                self.walking
                and not no_pos
                and _bot_alive(bot)
                and not _bot_combat(bot)
                and (bool(bot.get("lead")) or (lead is not None and dist_lead > FOLLOW_DIST_YD))
            )
            tk = self._track.get(guid)
            moved = tk is not None and math.hypot(x - tk["x"], y - tk["y"]) > STUCK_MOVED_YD

            if tk is None or moved or not expected:
                if tk is not None and tk["fired"]:
                    events.append(
                        {
                            "ev": "unstuck",
                            "t": t_ms,
                            "g": guid,
                            "x": tk["x"],
                            "y": tk["y"],
                            "z": tk["z"],
                            "seconds": round((t_ms - tk["since"]) / 1000.0, 1),
                            "lead": bool(bot.get("lead")),
                            "dist_lead": round(dist_lead, 1),
                        }
                    )
                self._track[guid] = {
                    "x": x,
                    "y": y,
                    "z": z,
                    "since": t_ms if expected else -1,
                    "fired": False,
                }
                continue

            if tk["since"] < 0:
                tk["since"] = t_ms
                continue

            if not tk["fired"] and (t_ms - tk["since"]) >= self.limit_ms:
                tk["fired"] = True
                events.append(
                    {
                        "ev": "stuck",
                        "t": t_ms,
                        "g": guid,
                        "x": tk["x"],
                        "y": tk["y"],
                        "z": tk["z"],
                        "seconds": round((t_ms - tk["since"]) / 1000.0, 1),
                        "lead": bool(bot.get("lead")),
                        "dist_lead": round(dist_lead, 1),
                    }
                )
        return events


def _make_check(check_id: str, verdict: str, detail: str, metrics: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
    out: Dict[str, Any] = {"id": check_id, "verdict": verdict, "detail": detail}
    if metrics:
        out["metrics"] = metrics
    return out


def _score_facing(frames: List[Dict[str, Any]], caps: Dict[str, bool], cfg: Dict[str, Any]) -> Dict[str, Any]:
    if not caps.get("facing", False):
        return _make_check("facing", "na", "facing capability absent in trace header")
    if not frames:
        return _make_check("facing", "na", "no frames recorded for facing check")

    hold_limit_s = float(cfg.get("facing_hold_seconds", 2.0))
    deg_limit = float(cfg.get("facing_degrees", 90.0))
    melee_yd = float(cfg.get("melee_yards", 6.0))

    has_facing_data = False
    prev_pos: Dict[str, tuple[float, float]] = {}
    open_runs: Dict[str, List[int]] = {}  # guid -> [from_ms, last_ms]
    counted: set[tuple[str, int]] = set()
    holds = 0
    samples = 0

    for frame in frames:
        t_ms = int(frame.get("t", 0))
        mobs_by_g = {
            str(m.get("g", "")): m
            for m in (frame.get("mobs") or [])
            if isinstance(m, dict) and m.get("g")
        }
        for bot in frame.get("bots") or []:
            if not isinstance(bot, dict):
                continue
            guid = str(bot.get("g", ""))
            fa = _bot_facing(bot)
            if fa is not None:
                has_facing_data = True
            no_pos = _bot_no_pos(bot)
            bx = float(bot.get("x", 0.0) or 0.0)
            by = float(bot.get("y", 0.0) or 0.0)
            prev = prev_pos.get(guid)
            if not no_pos:
                prev_pos[guid] = (bx, by)

            tg = str(bot.get("tg") or bot.get("target") or "")
            mob = mobs_by_g.get(tg) if tg else None
            mob_hp = float(mob.get("hp", 0) or 0) if mob is not None else 0.0
            in_melee = (
                mob is not None
                and mob_hp > 0
                and not no_pos
                and mob.get("x") is not None
                and mob.get("y") is not None
                and math.hypot(float(mob["x"]) - bx, float(mob["y"]) - by) <= melee_yd
            )
            if fa is None or not _bot_combat(bot) or not _bot_alive(bot) or not in_melee:
                open_runs.pop(guid, None)
                continue

            samples += 1
            mv = _bot_moving(bot)
            moved = prev is not None and math.hypot(bx - prev[0], by - prev[1]) >= 1.0
            standing = (mv is False or mv is None) and not moved
            if not standing or fa <= deg_limit:
                open_runs.pop(guid, None)
                continue

            run = open_runs.get(guid)
            if run is None or (t_ms - run[1]) > 3000:
                run = [t_ms, t_ms]
                open_runs[guid] = run
            else:
                run[1] = t_ms
            if ((t_ms - run[0]) / 1000.0) > hold_limit_s and (guid, run[0]) not in counted:
                counted.add((guid, run[0]))
                holds += 1

    if not has_facing_data:
        return _make_check("facing", "na", "no facing telemetry in frames")
    verdict = "fail" if holds > 0 else "pass"
    return _make_check(
        "facing",
        verdict,
        f"{holds} facing hold(s) over {hold_limit_s:.1f}s ({samples} melee sample(s))",
        {"holds": holds, "samples": samples},
    )


def _threat_top_entries(mob: Dict[str, Any]) -> List[tuple[str, int]]:
    out: List[tuple[str, int]] = []
    for item in mob.get("thr") or []:
        if isinstance(item, (list, tuple)) and len(item) >= 2:
            out.append((str(item[0]), int(item[1] or 0)))
        elif isinstance(item, dict) and item.get("g") is not None:
            out.append((str(item["g"]), int(item.get("pct", 0) or 0)))
    return out


def _score_threat_off_tank(
    frames: List[Dict[str, Any]],
    party: Dict[str, Dict[str, Any]],
    header_tank: str,
    caps: Dict[str, bool],
    cfg: Dict[str, Any],
) -> Dict[str, Any]:
    if not caps.get("threat", False):
        return _make_check("threat_off_tank", "na", "mob threat lists absent in trace header")
    if not frames:
        return _make_check("threat_off_tank", "na", "no frames recorded for threat check")

    limit_s = float(cfg.get("threat_off_tank_seconds", 4.0))
    member_guids = set(party.keys())
    for frame in frames:
        for bot in frame.get("bots") or []:
            if isinstance(bot, dict) and bot.get("g"):
                member_guids.add(str(bot["g"]))

    tank = ""
    if header_tank:
        for guid, mem in party.items():
            if guid == header_tank or mem.get("name") == header_tank:
                tank = guid
                break
        if not tank:
            tank = header_tank
    if not tank:
        for guid, mem in party.items():
            if mem.get("role") == "tank":
                tank = guid
                break

    has_threat = False
    held_counts: Dict[str, int] = {}
    for frame in frames:
        for mob in frame.get("mobs") or []:
            if not isinstance(mob, dict):
                continue
            thr = _threat_top_entries(mob)
            if thr:
                has_threat = True
                if float(mob.get("hp", 0) or 0) > 0 and thr[0][0] in member_guids:
                    held_counts[thr[0][0]] = held_counts.get(thr[0][0], 0) + 1

    if not has_threat:
        return _make_check("threat_off_tank", "na", "no mob threat telemetry in frames")

    if not tank and held_counts:
        tank = max(sorted(held_counts), key=lambda g: held_counts[g])

    open_holds: Dict[str, int] = {}
    worst_s = 0.0
    off_tank_holds = 0
    counted: set[tuple[str, int]] = set()
    for frame in frames:
        t_ms = int(frame.get("t", 0))
        for mob in frame.get("mobs") or []:
            if not isinstance(mob, dict):
                continue
            mob_g = str(mob.get("g", ""))
            thr = _threat_top_entries(mob)
            if not thr or float(mob.get("hp", 0) or 0) <= 0 or mob.get("cc") or mob.get("ev"):
                open_holds.pop(mob_g, None)
                continue
            top_g, top_pct = thr[0]
            tied_tank = any(g == tank and pct >= 100 for g, pct in thr)
            if top_g == tank or top_g not in member_guids or tied_tank or top_pct < 100:
                open_holds.pop(mob_g, None)
                continue
            start_ms = open_holds.setdefault(mob_g, t_ms)
            dur_s = max(0.0, (t_ms - start_ms) / 1000.0)
            if dur_s > worst_s:
                worst_s = dur_s
            if dur_s > limit_s and (mob_g, start_ms) not in counted:
                counted.add((mob_g, start_ms))
                off_tank_holds += 1

    verdict = "fail" if off_tank_holds > 0 else "pass"
    return _make_check(
        "threat_off_tank",
        verdict,
        f"{off_tank_holds} off-tank hold(s) (worst {worst_s:.1f}s, limit {limit_s:.1f}s)",
        {"holds": off_tank_holds, "worst_seconds": round(worst_s, 2)},
    )


def score_trace(records: Iterable[Dict[str, Any]], thresholds: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
    """Score parsed bt-trace records (module `kind` and donor `k`) and return verdicts."""
    cfg = dict(DEFAULT_THRESHOLDS)
    if thresholds:
        cfg.update(thresholds)

    run_id = ""
    header_tank = ""
    caps: Dict[str, bool] = {}
    party: Dict[str, Dict[str, Any]] = {}
    frames: List[Dict[str, Any]] = []
    events: List[Dict[str, Any]] = []

    for rec in records:
        if not isinstance(rec, dict):
            continue
        kind = _record_kind(rec)
        if kind == "header":
            run_id = str(rec.get("run", ""))
            header_tank = str(rec.get("tank", "") or "")
            caps = _parse_caps(rec.get("caps"))
        elif kind == "party":
            guid = str(rec.get("g", ""))
            if guid:
                party[guid] = rec
        elif kind == "frame":
            frames.append(rec)
        elif kind == "event":
            events.append(rec)

    checks: List[Dict[str, Any]] = []

    # 1. Capability-gated checks that require C++ telemetry not present in LiveState
    checks.append(_score_facing(frames, caps, cfg))
    checks.append(_score_threat_off_tank(frames, party, header_tank, caps, cfg))

    # 2. Deaths (alive True -> False transitions across frames, or death/wipe events)
    death_events = [ev for ev in events if ev.get("ev") in ("death", "wipe")]
    if not frames and not death_events:
        checks.append(_make_check("deaths", "na", "no frames recorded"))
    else:
        prev_alive: Dict[str, bool] = {}
        frame_deaths = 0
        for frame in frames:
            for bot in frame.get("bots") or []:
                guid = str(bot.get("g", ""))
                alive = _bot_alive(bot)
                if guid in prev_alive and prev_alive[guid] and not alive:
                    frame_deaths += 1
                prev_alive[guid] = alive
        deaths = frame_deaths if frame_deaths > 0 else len(death_events)
        verdict = "pass" if deaths <= int(cfg["deaths_max"]) else "fail"
        checks.append(_make_check("deaths", verdict, f"observed {deaths} death(s)", {"deaths": deaths}))

    # 3. Feed stalls (frame timestamp gaps)
    has_via = any("via" in fr for fr in frames)
    feed_frames = [fr for fr in frames if fr.get("via") == "feed"] if has_via else frames
    if caps.get("feed") is False or len(feed_frames) < 2:
        checks.append(_make_check("feed_stalls", "na", "fewer than 2 frames recorded"))
    else:
        max_gap_s = 0.0
        prev_t = int(feed_frames[0].get("t", 0))
        for frame in feed_frames[1:]:
            cur_t = int(frame.get("t", 0))
            gap_s = max(0.0, (cur_t - prev_t) / 1000.0)
            if gap_s > max_gap_s:
                max_gap_s = gap_s
            prev_t = cur_t
        limit_s = float(cfg["feed_stall_seconds"])
        verdict = "fail" if max_gap_s > limit_s else "pass"
        checks.append(
            _make_check(
                "feed_stalls",
                verdict,
                f"max frame gap {max_gap_s:.2f}s (limit {limit_s:.2f}s)",
                {"max_gap_seconds": round(max_gap_s, 2)},
            )
        )

    # 4. Order refusals / plan rejections
    if not caps.get("orders", True):
        checks.append(_make_check("order_refusals", "na", "orders capability absent"))
    else:
        refusals = sum(1 for ev in events if _is_refusal_event(ev))
        warn_at = int(cfg["order_refusal_warn"])
        verdict = "fail" if refusals >= warn_at else "pass"
        checks.append(
            _make_check(
                "order_refusals",
                verdict,
                f"{refusals} refused/rejected order(s)",
                {"refusals": refusals},
            )
        )

    # 5. Stuck detection (uses recorded stuck events or walk-enabled frames)
    stuck_events = [ev for ev in events if ev.get("ev") == "stuck"]
    walk_events = [ev for ev in events if ev.get("ev") in ("walk_start", "walk_end")]
    if not caps.get("walks", False) and not stuck_events and not walk_events:
        checks.append(_make_check("stuck", "na", "walk tracking not enabled in trace"))
    else:
        detected = len(stuck_events)
        if detected == 0 and frames and (caps.get("walks", False) or walk_events):
            detector = StuckDetector(float(cfg["stuck_seconds"]))
            if walk_events:
                walk_idx = 0
                for frame in frames:
                    ft = int(frame.get("t", 0))
                    while walk_idx < len(walk_events) and int(walk_events[walk_idx].get("t", 0)) <= ft:
                        detector.set_walking(walk_events[walk_idx].get("ev") == "walk_start")
                        walk_idx += 1
                    detected += sum(1 for item in detector.feed(frame) if item["ev"] == "stuck")
            else:
                detector.set_walking(True)
                for frame in frames:
                    detected += sum(1 for item in detector.feed(frame) if item["ev"] == "stuck")
        verdict = "fail" if detected > 0 else "pass"
        checks.append(_make_check("stuck", verdict, f"{detected} stuck event(s)", {"stuck_count": detected}))

    # 6. Idle share (alive, out of combat, full hp & power)
    if len(frames) < 2:
        checks.append(_make_check("idle_share", "na", "fewer than 2 frames recorded"))
    else:
        idle_frames = 0
        for frame in frames:
            bots = frame.get("bots") or []
            if bots and all(
                _bot_alive(b)
                and not _bot_combat(b)
                and (_bot_hp_pct(b) if _bot_hp_pct(b) is not None else 100.0) >= 99.0
                and (_bot_pow_pct(b) if _bot_pow_pct(b) is not None else 100.0) >= 99.0
                for b in bots
            ):
                idle_frames += 1
        share = idle_frames / float(len(frames))
        max_share = float(cfg["idle_share_max"])
        verdict = "fail" if share > max_share else "pass"
        checks.append(
            _make_check(
                "idle_share",
                verdict,
                f"idle share {share:.2f} (max {max_share:.2f})",
                {"idle_share": round(share, 3)},
            )
        )

    # 7. Integrity checks (report-only: pass / warn / na)
    action_events: List[Dict[str, Any]] = []
    stuck_pair_events: List[Dict[str, Any]] = []
    for ev in events:
        data = _event_data(ev)
        act = data.get("action") if data.get("action") is not None else ev.get("action")
        if act is not None and str(act).strip():
            item: Dict[str, Any] = {"action": str(act).strip()}
            if data.get("ok") is not None:
                item["ok"] = data["ok"]
            elif ev.get("ok") is not None:
                item["ok"] = ev["ok"]
            elif data.get("reply") == "err" or ev.get("ev") in ("order_refused", "plan_step_failed", "refusal"):
                item["ok"] = False
            else:
                item["ok"] = True
            target = data.get("target") if data.get("target") is not None else ev.get("target")
            if target is not None:
                item["target"] = str(target)
            action_events.append(item)
        ev_name = str(ev.get("ev") or ev.get("kind") or ev.get("k") or "").strip().lower()
        if ev_name in ("stuck", "unstuck"):
            stuck_pair_events.append({"kind": ev_name})

    if len(action_events) < 4:
        checks.append(_make_check("action_ping_pong", "na", "fewer than 4 action events recorded"))
    else:
        pp_issues = _integrity.check_action_ping_pong(action_events)
        if pp_issues:
            checks.append(
                _make_check(
                    "action_ping_pong",
                    "warn",
                    f"{len(pp_issues)} ping-pong loop(s) detected",
                    {"count": len(pp_issues), "first": pp_issues[0].message},
                )
            )
        else:
            checks.append(
                _make_check(
                    "action_ping_pong",
                    "pass",
                    f"no ping-pong loops across {len(action_events)} action event(s)",
                    {"action_events": len(action_events)},
                )
            )

    if not action_events:
        checks.append(_make_check("bounded_retry", "na", "no action events recorded"))
    else:
        br_issues = _integrity.check_bounded_retries(action_events)
        if br_issues:
            checks.append(
                _make_check(
                    "bounded_retry",
                    "warn",
                    f"{len(br_issues)} bounded-retry violation(s) detected",
                    {"count": len(br_issues), "first": br_issues[0].message},
                )
            )
        else:
            checks.append(
                _make_check(
                    "bounded_retry",
                    "pass",
                    f"retries bounded across {len(action_events)} action event(s)",
                    {"action_events": len(action_events)},
                )
            )

    if not stuck_pair_events:
        checks.append(_make_check("stuck_unstuck_pairing", "na", "no stuck/unstuck events recorded"))
    else:
        su_issues = _integrity.check_stuck_unstuck_pairing(stuck_pair_events)
        if su_issues:
            checks.append(
                _make_check(
                    "stuck_unstuck_pairing",
                    "warn",
                    f"{len(su_issues)} stuck/unstuck pairing issue(s) detected",
                    {"count": len(su_issues), "first": su_issues[0].message},
                )
            )
        else:
            checks.append(
                _make_check(
                    "stuck_unstuck_pairing",
                    "pass",
                    f"all {len(stuck_pair_events)} stuck/unstuck event(s) paired",
                    {"event_count": len(stuck_pair_events)},
                )
            )

    counts = {"pass": 0, "fail": 0, "na": 0}
    for chk in checks:
        v = chk["verdict"]
        counts[v] = counts.get(v, 0) + 1
    overall = "fail" if counts["fail"] > 0 else ("pass" if counts["pass"] > 0 else "na")
    return {
        "schema": "bt-trace-score",
        "v": 1,
        "run": run_id,
        "summary": {**counts, "overall": overall},
        "checks": checks,
    }


def score_trace_file(path: str | Path, thresholds: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
    """Read a JSONL trace file from disk and score it."""
    records: List[Dict[str, Any]] = []
    with open(path, "r", encoding="utf-8") as fh:
        for line in fh:
            stripped = line.strip()
            if not stripped:
                continue
            records.append(json.loads(stripped))
    return score_trace(records, thresholds=thresholds)


_DECISION_EVENTS = frozenset({
    "decision",
    "plan_created",
    "plan_accepted",
    "plan_decision",
    "llm_plan",
    "mindset",
    "goal_update",
})

_DISPATCH_EVENTS = frozenset({
    "dispatch",
    "action_dispatch",
    "order",
    "action_claimed",
    "action_sent",
    "plan_queued",
    "plan_step_started",
})

_OUTCOME_EVENTS = frozenset({
    "outcome",
    "action_outcome",
    "order_refused",
    "plan_lint_reject",
    "plan_rejected",
    "plan_step_completed",
    "plan_step_failed",
    "plan_interrupted",
    "refusal",
    "stuck",
    "death",
    "walk_start",
    "walk_end",
})


def _classify_event(ev_name: str) -> str:
    if ev_name in _DECISION_EVENTS:
        return "decision"
    if ev_name in _DISPATCH_EVENTS:
        return "dispatch"
    if ev_name in _OUTCOME_EVENTS:
        return "outcome"
    return "event"


def _summarize_payload(data: Dict[str, Any]) -> str:
    parts: List[str] = []
    for key in (
        "action", "step", "steps", "posture", "thought", "status", "outcome",
        "reason", "error", "reply", "msg", "order", "goal", "detail",
    ):
        if key in data and data[key] not in (None, "", []):
            val = data[key]
            if isinstance(val, (dict, list)):
                s = json.dumps(val, separators=(",", ":"), default=str)
            else:
                s = str(val)
            if len(s) > 100:
                s = s[:97] + "..."
            parts.append(f"{key}={s}")
    if not parts:
        extra = {
            k: v for k, v in data.items()
            if k not in ("k", "kind", "t", "ev", "bot_guid", "g", "bot_name", "name")
            and v not in (None, "")
        }
        if extra:
            s = json.dumps(extra, separators=(",", ":"), default=str)
            if len(s) > 120:
                s = s[:117] + "..."
            parts.append(s)
    return " ".join(parts)


def build_trace_timeline(
    records: Iterable[Dict[str, Any]],
    *,
    include_frames: bool = False,
    bot_filter: Optional[str] = None,
    kind_filter: Optional[str] = None,
) -> Dict[str, Any]:
    """Build an offline timeline across mixed module/donor trace schemas."""
    recs = list(records)
    head = next((r for r in recs if _record_kind(r) in ("head", "header")), None)
    tail = next((r for r in reversed(recs) if _record_kind(r) in ("tail", "end")), None)
    caps = _parse_caps(head.get("caps")) if head else {}
    run_id = (head or {}).get("run", "unknown")

    bot_norm = str(bot_filter).strip().lower() if bot_filter else None
    kind_norm = str(kind_filter).strip().lower() if kind_filter and kind_filter != "all" else None

    entries: List[Dict[str, Any]] = []
    counts: Dict[str, int] = {
        "decisions": 0,
        "dispatches": 0,
        "outcomes": 0,
        "events": 0,
        "frames": 0,
    }
    missing_counts: Dict[str, int] = {
        "no_pos_samples": 0,
        "missing_hp_samples": 0,
        "missing_pow_samples": 0,
        "missing_facing_samples": 0,
    }

    for rec in recs:
        rkind = _record_kind(rec)
        t_ms = int(rec.get("t", 0) or 0)
        if rkind == "event":
            ev_name = str(rec.get("ev") or "unknown")
            data = _event_data(rec)
            category = _classify_event(ev_name)
            bot_guid = data.get("bot_guid") if data.get("bot_guid") is not None else rec.get("g")
            bot_name = data.get("bot_name") or rec.get("name") or ""
            if bot_norm:
                guid_match = bot_guid is not None and str(bot_guid).lower() == bot_norm
                name_match = str(bot_name).lower() == bot_norm
                if not (guid_match or name_match):
                    continue
            counts["events"] += 1
            if category == "decision":
                counts["decisions"] += 1
            elif category == "dispatch":
                counts["dispatches"] += 1
            elif category == "outcome":
                counts["outcomes"] += 1

            if kind_norm and category != kind_norm:
                continue
            entries.append({
                "t_ms": t_ms,
                "category": category,
                "ev": ev_name,
                "bot_guid": bot_guid,
                "bot_name": bot_name,
                "summary": _summarize_payload(data),
            })
        elif rkind == "frame":
            bots = rec.get("bots") or []
            counts["frames"] += 1
            matched_bots: List[Dict[str, Any]] = []
            for bot in bots:
                g = bot.get("g") if bot.get("g") is not None else bot.get("bot_guid")
                nm = bot.get("name") or bot.get("bot_name") or ""
                if bot_norm:
                    if not ((g is not None and str(g).lower() == bot_norm) or str(nm).lower() == bot_norm):
                        continue
                matched_bots.append(bot)
                if _bot_no_pos(bot):
                    missing_counts["no_pos_samples"] += 1
                if _bot_hp_pct(bot) is None:
                    missing_counts["missing_hp_samples"] += 1
                if _bot_pow_pct(bot) is None:
                    missing_counts["missing_pow_samples"] += 1
                if _bot_facing(bot) is None:
                    missing_counts["missing_facing_samples"] += 1

            if include_frames and (not kind_norm or kind_norm == "frame"):
                if bot_norm and not matched_bots:
                    continue
                summaries = []
                for bot in matched_bots:
                    g = bot.get("g") if bot.get("g") is not None else bot.get("bot_guid")
                    hp = _bot_hp_pct(bot)
                    hp_s = f"{hp:.0f}%" if hp is not None else "na"
                    cb = "combat" if _bot_combat(bot) else "idle"
                    summaries.append(f"bot={g}(hp={hp_s},{cb})")
                entries.append({
                    "t_ms": t_ms,
                    "category": "frame",
                    "ev": "frame",
                    "bot_guid": None,
                    "bot_name": "",
                    "summary": ", ".join(summaries) if summaries else "empty frame",
                })

    missing_telemetry: List[str] = []
    if head is None:
        missing_telemetry.append("missing_head_record")
    for cap_name in ("facing", "threat", "walks", "orders"):
        if head is not None and not caps.get(cap_name, False):
            missing_telemetry.append(f"cap_unavailable:{cap_name}")
    if counts["frames"] == 0:
        missing_telemetry.append("no_frames_recorded")
    if counts["events"] == 0:
        missing_telemetry.append("no_events_recorded")
    for key, label in (
        ("no_pos_samples", "frame_no_pos"),
        ("missing_hp_samples", "frame_missing_hp"),
        ("missing_pow_samples", "frame_missing_pow"),
        ("missing_facing_samples", "frame_missing_facing"),
    ):
        if missing_counts[key] > 0:
            missing_telemetry.append(f"{label}:{missing_counts[key]}")

    return {
        "schema": "bt-trace-timeline",
        "v": 1,
        "run": run_id,
        "tail_reason": (tail or {}).get("reason"),
        "counts": counts,
        "caps": caps,
        "missing_telemetry": missing_telemetry,
        "entries": entries,
    }


def build_trace_timeline_file(
    path: str | Path,
    *,
    include_frames: bool = False,
    bot_filter: Optional[str] = None,
    kind_filter: Optional[str] = None,
) -> Dict[str, Any]:
    """Read a JSONL trace file from disk and build an offline timeline."""
    records: List[Dict[str, Any]] = []
    with open(path, "r", encoding="utf-8") as fh:
        for line in fh:
            stripped = line.strip()
            if not stripped:
                continue
            records.append(json.loads(stripped))
    return build_trace_timeline(
        records,
        include_frames=include_frames,
        bot_filter=bot_filter,
        kind_filter=kind_filter,
    )


def format_trace_timeline(timeline: Dict[str, Any], score: Optional[Dict[str, Any]] = None) -> str:
    """Format an offline trace timeline (and optional score) for CLI output."""
    c = timeline.get("counts", {})
    lines = [
        f"Trace Timeline: run={timeline.get('run', 'unknown')} "
        f"decisions={c.get('decisions', 0)} dispatches={c.get('dispatches', 0)} "
        f"outcomes={c.get('outcomes', 0)} events={c.get('events', 0)} frames={c.get('frames', 0)}"
    ]
    missing = timeline.get("missing_telemetry") or []
    lines.append("Missing telemetry: " + (", ".join(missing) if missing else "none"))
    for entry in timeline.get("entries", []):
        bot_tag = entry.get("bot_name") or (
            f"bot#{entry['bot_guid']}" if entry.get("bot_guid") is not None else "-"
        )
        summary = entry.get("summary") or ""
        lines.append(
            f"[{entry.get('t_ms', 0):>7d}ms] {entry.get('category', 'event'):<8s} "
            f"{entry.get('ev', ''):<18s} {bot_tag:<14s} {summary}".rstrip()
        )
    if score is not None:
        s = score.get("summary", {})
        lines.append(
            f"Score: overall={s.get('overall', 'na')} "
            f"pass={s.get('pass', 0)} fail={s.get('fail', 0)} na={s.get('na', 0)}"
        )
    return "\n".join(lines)


def _load_jsonl_records(path: str | Path) -> List[Dict[str, Any]]:
    records: List[Dict[str, Any]] = []
    with open(path, "r", encoding="utf-8") as fh:
        for line in fh:
            stripped = line.strip()
            if not stripped:
                continue
            records.append(json.loads(stripped))
    return records


def _timeline_signature(entry: Dict[str, Any]) -> tuple:
    bot = entry.get("bot_guid")
    bot_key = str(bot) if bot is not None else str(entry.get("bot_name") or "")
    return (
        str(entry.get("category") or ""),
        str(entry.get("ev") or ""),
        bot_key,
        str(entry.get("summary") or ""),
    )


def compare_trace_timelines(
    trace_a: Any,
    trace_b: Any,
    *,
    include_frames: bool = False,
    bot_filter: Optional[str] = None,
    kind_filter: Optional[str] = None,
    include_score: bool = False,
) -> Dict[str, Any]:
    """Compare two trace timelines (or raw record sequences) offline.

    Reports missing telemetry signals alongside count, capability, sequence,
    and optional score differences.
    """
    raw_a = list(trace_a) if not isinstance(trace_a, dict) else None
    raw_b = list(trace_b) if not isinstance(trace_b, dict) else None

    tl_a = (
        dict(trace_a)
        if isinstance(trace_a, dict)
        else build_trace_timeline(
            raw_a,
            include_frames=include_frames,
            bot_filter=bot_filter,
            kind_filter=kind_filter,
        )
    )
    tl_b = (
        dict(trace_b)
        if isinstance(trace_b, dict)
        else build_trace_timeline(
            raw_b,
            include_frames=include_frames,
            bot_filter=bot_filter,
            kind_filter=kind_filter,
        )
    )

    counts_a = tl_a.get("counts") or {}
    counts_b = tl_b.get("counts") or {}
    counts_diff: Dict[str, Dict[str, int]] = {}
    for key in ("decisions", "dispatches", "outcomes", "events", "frames"):
        va = int(counts_a.get(key, 0) or 0)
        vb = int(counts_b.get(key, 0) or 0)
        counts_diff[key] = {"a": va, "b": vb, "delta": vb - va}

    caps_a = dict(tl_a.get("caps") or {})
    caps_b = dict(tl_b.get("caps") or {})
    all_caps = sorted(set(caps_a) | set(caps_b))
    caps_diff: Dict[str, Any] = {
        "only_in_a": [k for k in all_caps if k in caps_a and k not in caps_b],
        "only_in_b": [k for k in all_caps if k in caps_b and k not in caps_a],
        "changed": {
            k: {"a": caps_a.get(k), "b": caps_b.get(k)}
            for k in all_caps
            if k in caps_a and k in caps_b and bool(caps_a.get(k)) != bool(caps_b.get(k))
        },
    }

    miss_a = list(tl_a.get("missing_telemetry") or [])
    miss_b = list(tl_b.get("missing_telemetry") or [])
    set_a = set(miss_a)
    set_b = set(miss_b)
    signal_gaps: List[str] = []
    for key in ("decisions", "dispatches", "outcomes", "frames"):
        va = counts_diff[key]["a"]
        vb = counts_diff[key]["b"]
        if va > 0 and vb == 0:
            signal_gaps.append(f"b_missing_{key}")
        elif vb > 0 and va == 0:
            signal_gaps.append(f"a_missing_{key}")

    missing_signals = {
        "a": miss_a,
        "b": miss_b,
        "only_in_a": sorted(set_a - set_b),
        "only_in_b": sorted(set_b - set_a),
        "shared": sorted(set_a & set_b),
        "signal_gaps": signal_gaps,
    }

    entries_a = list(tl_a.get("entries") or [])
    entries_b = list(tl_b.get("entries") or [])
    max_len = max(len(entries_a), len(entries_b))
    changed_steps: List[Dict[str, Any]] = []
    added_steps: List[Dict[str, Any]] = []
    removed_steps: List[Dict[str, Any]] = []

    for idx in range(max_len):
        ea = entries_a[idx] if idx < len(entries_a) else None
        eb = entries_b[idx] if idx < len(entries_b) else None
        if ea is None and eb is not None:
            added_steps.append({"index": idx, "entry": eb})
        elif eb is None and ea is not None:
            removed_steps.append({"index": idx, "entry": ea})
        elif ea is not None and eb is not None:
            if _timeline_signature(ea) != _timeline_signature(eb):
                changed_steps.append({"index": idx, "a": ea, "b": eb})

    score_diff: Optional[Dict[str, Any]] = None
    if include_score and raw_a is not None and raw_b is not None:
        sa = score_trace(raw_a)
        sb = score_trace(raw_b)
        by_a = {c["id"]: c["verdict"] for c in sa.get("checks", [])}
        by_b = {c["id"]: c["verdict"] for c in sb.get("checks", [])}
        verdict_changes = {
            cid: {"a": by_a.get(cid), "b": by_b.get(cid)}
            for cid in sorted(set(by_a) | set(by_b))
            if by_a.get(cid) != by_b.get(cid)
        }
        score_diff = {
            "a_overall": sa.get("summary", {}).get("overall", "na"),
            "b_overall": sb.get("summary", {}).get("overall", "na"),
            "verdict_changes": verdict_changes,
        }

    has_differences = bool(
        changed_steps
        or added_steps
        or removed_steps
        or any(d["delta"] != 0 for d in counts_diff.values())
        or caps_diff["only_in_a"]
        or caps_diff["only_in_b"]
        or caps_diff["changed"]
        or (score_diff and (score_diff["verdict_changes"] or score_diff["a_overall"] != score_diff["b_overall"]))
    )
    has_missing = bool(miss_a or miss_b or signal_gaps)

    out: Dict[str, Any] = {
        "schema": "bt-trace-compare",
        "v": 1,
        "runs": {
            "a": tl_a.get("run", "unknown"),
            "b": tl_b.get("run", "unknown"),
        },
        "counts_diff": counts_diff,
        "caps_diff": caps_diff,
        "missing_signals": missing_signals,
        "sequence_diff": {
            "changed": changed_steps,
            "added": added_steps,
            "removed": removed_steps,
        },
        "summary": {
            "identical": not has_differences and not has_missing,
            "has_differences": has_differences,
            "has_missing_signals": has_missing,
        },
    }
    if score_diff is not None:
        out["score_diff"] = score_diff
    return out


def compare_trace_files(
    path_a: str | Path,
    path_b: str | Path,
    *,
    include_frames: bool = False,
    bot_filter: Optional[str] = None,
    kind_filter: Optional[str] = None,
    include_score: bool = False,
) -> Dict[str, Any]:
    """Read two JSONL trace files from disk and compare their timelines."""
    return compare_trace_timelines(
        _load_jsonl_records(path_a),
        _load_jsonl_records(path_b),
        include_frames=include_frames,
        bot_filter=bot_filter,
        kind_filter=kind_filter,
        include_score=include_score,
    )


def format_trace_comparison(comp: Dict[str, Any]) -> str:
    """Format an offline trace comparison for CLI output."""
    runs = comp.get("runs", {})
    lines = [f"Trace Comparison: a={runs.get('a', 'unknown')} vs b={runs.get('b', 'unknown')}"]
    cd = comp.get("counts_diff", {})
    count_parts = [
        f"{k}: {v.get('a', 0)}->{v.get('b', 0)} ({v.get('delta', 0):+d})"
        for k, v in cd.items()
    ]
    lines.append("Counts: " + ", ".join(count_parts))
    ms = comp.get("missing_signals", {})
    lines.append(
        "Missing signals A: " + (", ".join(ms.get("a") or []) or "none")
        + " | B: " + (", ".join(ms.get("b") or []) or "none")
    )
    if ms.get("signal_gaps"):
        lines.append("Signal gaps: " + ", ".join(ms["signal_gaps"]))
    seq = comp.get("sequence_diff", {})
    lines.append(
        f"Sequence diffs: changed={len(seq.get('changed', []))} "
        f"added={len(seq.get('added', []))} removed={len(seq.get('removed', []))}"
    )
    for item in seq.get("changed", []):
        ea, eb = item["a"], item["b"]
        lines.append(
            f"  ~ step {item['index']}: A({ea.get('category')}:{ea.get('ev')} {ea.get('summary', '')}) "
            f"!= B({eb.get('category')}:{eb.get('ev')} {eb.get('summary', '')})".rstrip()
        )
    for item in seq.get("added", []):
        eb = item["entry"]
        lines.append(f"  + step {item['index']}: {eb.get('category')}:{eb.get('ev')} {eb.get('summary', '')}".rstrip())
    for item in seq.get("removed", []):
        ea = item["entry"]
        lines.append(f"  - step {item['index']}: {ea.get('category')}:{ea.get('ev')} {ea.get('summary', '')}".rstrip())
    if "score_diff" in comp:
        sd = comp["score_diff"]
        lines.append(f"Score: {sd.get('a_overall')} -> {sd.get('b_overall')} changes={sd.get('verdict_changes')}")
    return "\n".join(lines)


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Offline trace timeline, comparison, and scorer for mixed module/donor bt-trace JSONL logs."
    )
    parser.add_argument("trace_path", help="Path to a .jsonl trace file.")
    parser.add_argument("--compare", dest="compare_path", default=None, help="Optional second .jsonl trace file to compare against.")
    parser.add_argument("--timeline", action="store_true", help="Print timeline (default).")
    parser.add_argument("--score", action="store_true", help="Include offline score checks.")
    parser.add_argument("--json", action="store_true", help="Emit JSON output.")
    parser.add_argument("--include-frames", action="store_true", help="Include frame records in timeline.")
    parser.add_argument("--bot", dest="bot_filter", default=None, help="Filter by bot GUID or name.")
    parser.add_argument(
        "--kind",
        dest="kind_filter",
        default="all",
        choices=("all", "decision", "dispatch", "outcome", "event", "frame"),
        help="Filter timeline entries by category.",
    )
    args = parser.parse_args(list(argv) if argv is not None else None)

    path = Path(args.trace_path)
    if not path.is_file():
        print(f"Trace file not found: {path}", file=sys.stderr)
        return 2

    try:
        records = _load_jsonl_records(path)
    except Exception as exc:
        print(f"Failed to read trace file {path}: {exc}", file=sys.stderr)
        return 2

    if args.compare_path:
        other_path = Path(args.compare_path)
        if not other_path.is_file():
            print(f"Comparison trace file not found: {other_path}", file=sys.stderr)
            return 2
        try:
            other_records = _load_jsonl_records(other_path)
        except Exception as exc:
            print(f"Failed to read comparison trace file {other_path}: {exc}", file=sys.stderr)
            return 2
        comp = compare_trace_timelines(
            records,
            other_records,
            include_frames=args.include_frames,
            bot_filter=args.bot_filter,
            kind_filter=args.kind_filter,
            include_score=args.score,
        )
        if args.json:
            print(json.dumps(comp, indent=2))
        else:
            print(format_trace_comparison(comp))
        return 0

    timeline = build_trace_timeline(
        records,
        include_frames=args.include_frames,
        bot_filter=args.bot_filter,
        kind_filter=args.kind_filter,
    )
    score = score_trace(records) if args.score else None

    if args.json:
        payload = {"timeline": timeline}
        if score is not None:
            payload["score"] = score
        print(json.dumps(payload, indent=2))
    else:
        print(format_trace_timeline(timeline, score=score))

    if score is not None and score.get("summary", {}).get("overall") == "fail":
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
