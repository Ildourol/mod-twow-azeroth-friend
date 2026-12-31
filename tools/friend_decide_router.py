"""Pure HTTP /v3/decide router for AzerothFriend.

Pure Python 3 stdlib module implementing:
- validate_llm_decision(raw): validates an LLM decision payload shape
- build_local_drive_plan(payload, reason): fail-open local fallback decision
- handle_v3_decide(...): budget -> circuit breaker -> llm_fn -> validation ->
  fail-open fallback -> chat_gate speech enforcement -> market bias -> rollup
"""

from __future__ import annotations

import time
from typing import Any, Callable, Dict, Optional, Tuple


def validate_llm_decision(raw: Any) -> Tuple[bool, Optional[Dict[str, Any]], str]:
    """Validate an LLM decision dictionary.

    Returns (is_valid, normalized_decision_or_none, reason).
    """
    if not isinstance(raw, dict):
        return False, None, "invalid_decision_type"

    decision_obj = raw.get("decision") if isinstance(raw.get("decision"), dict) else raw
    action = decision_obj.get("action")
    intent = decision_obj.get("intent")
    has_action = isinstance(action, str) and bool(action.strip())
    has_intent = isinstance(intent, str) and bool(intent.strip())

    if not has_action and not has_intent:
        return False, None, "missing_action"

    try:
        import friend_decision_schema

        schema_input: Dict[str, Any] = dict(decision_obj)
        injected_intent = False
        if not has_intent and has_action:
            schema_input["intent"] = "continue"
            injected_intent = True

        res = friend_decision_schema.validate_llm_decision(schema_input)
        if not res.ok:
            return False, None, (res.errors[0] if res.errors else "invalid_decision")

        normalized: Dict[str, Any] = dict(res.data)
        if injected_intent:
            normalized.pop("intent", None)
        if has_action:
            normalized["action"] = action.strip()
        else:
            normalized.setdefault("action", res.data["intent"])
        if isinstance(normalized.get("speech"), str):
            normalized["speech"] = normalized["speech"].strip()
        return True, normalized, "ok"
    except ImportError:
        pass

    if not has_action:
        return False, None, "missing_action"

    normalized = dict(decision_obj)
    normalized["action"] = action.strip()

    speech = normalized.get("speech")
    if speech is not None and not isinstance(speech, str):
        return False, None, "invalid_speech_type"
    if isinstance(speech, str):
        normalized["speech"] = speech.strip()

    return True, normalized, "ok"


def build_local_drive_plan(payload: Dict[str, Any], reason: str = "local_fallback") -> Dict[str, Any]:
    """Construct a safe fail-open local-drive decision plan."""
    state = payload.get("state") if isinstance(payload.get("state"), dict) else {}
    context = payload.get("context") if isinstance(payload.get("context"), dict) else {}
    interactive = bool(payload.get("interactive", False))

    if state.get("in_combat") or context.get("in_combat"):
        action = "combat_assist"
    elif state.get("needs_rest") or context.get("needs_rest"):
        action = "rest"
    elif interactive:
        action = "acknowledge"
    else:
        action = "hold"

    return {
        "action": action,
        "target": state.get("target") or context.get("target"),
        "reason": reason,
        "speech": "",
        "steps": [],
    }


def _is_budget_paused(budget_ledger: Any) -> bool:
    if budget_ledger is None:
        return False
    is_paused_fn = getattr(budget_ledger, "is_paused", None)
    if callable(is_paused_fn):
        try:
            return bool(is_paused_fn())
        except Exception:
            return False
    return False


def _check_budget(budget_ledger: Any, payload: Dict[str, Any]) -> Tuple[bool, str]:
    if budget_ledger is None:
        return True, "ok"
    if _is_budget_paused(budget_ledger):
        return False, "paid_llm_paused"
    try:
        can_spend = getattr(budget_ledger, "can_spend", None)
        if callable(can_spend):
            est = float(payload.get("estimated_usd", 0.001))
            prio = "interactive" if payload.get("interactive") else "autonomous"
            res = can_spend(est, priority_class=prio)
            if isinstance(res, tuple):
                allowed = bool(res[0])
                reason = str(res[1]) if len(res) > 1 else ("ok" if allowed else "budget_exhausted")
                return allowed, reason
            return (bool(res), "ok" if res else "budget_exhausted")
        for method_name in ("allow", "check"):
            fn = getattr(budget_ledger, method_name, None)
            if callable(fn):
                res = fn()
                if isinstance(res, tuple):
                    allowed = bool(res[0])
                    reason = str(res[1]) if len(res) > 1 else ("ok" if allowed else "budget_exhausted")
                    return allowed, reason
                return (bool(res), "ok" if res else "budget_exhausted")
        if callable(budget_ledger):
            res = budget_ledger(payload)
            if isinstance(res, tuple):
                allowed = bool(res[0])
                reason = str(res[1]) if len(res) > 1 else ("ok" if allowed else "budget_exhausted")
                return allowed, reason
            return (bool(res), "ok" if res else "budget_exhausted")
    except Exception:
        return False, "budget_check_error"
    return True, "ok"


def _check_circuit_breaker(provider_router: Any) -> Tuple[bool, str]:
    if provider_router is None:
        return True, "ok"
    try:
        next_avail = getattr(provider_router, "next_available", None)
        if callable(next_avail):
            if next_avail() is None:
                return False, "circuit_open"
            return True, "ok"
        for method_name in ("allow", "allow_request", "check_circuit"):
            fn = getattr(provider_router, method_name, None)
            if callable(fn):
                res = fn()
                if isinstance(res, tuple):
                    allowed = bool(res[0])
                    reason = str(res[1]) if len(res) > 1 else ("ok" if allowed else "circuit_open")
                    return allowed, reason
                return (bool(res), "ok" if res else "circuit_open")
        is_open = getattr(provider_router, "is_open", None)
        if callable(is_open):
            if bool(is_open()):
                return False, "circuit_open"
            return True, "ok"
        if isinstance(is_open, bool):
            return (not is_open, "circuit_open" if is_open else "ok")
    except Exception:
        return False, "circuit_check_error"
    return True, "ok"


def _notify_provider(provider_router: Any, *, success: bool) -> None:
    if provider_router is None:
        return
    try:
        fn_name = "record_success" if success else "record_failure"
        fn = getattr(provider_router, fn_name, None)
        if callable(fn):
            fn()
    except Exception:
        pass


def _extract_int(mapping: Dict[str, Any], *keys: str, default: int = 0) -> int:
    for key in keys:
        val = mapping.get(key)
        if val is not None:
            try:
                return int(val)
            except (TypeError, ValueError):
                continue
    return default


def _extract_item_entry(payload: Dict[str, Any], decision: Dict[str, Any]) -> Optional[int]:
    for source in (
        decision,
        payload.get("context") if isinstance(payload.get("context"), dict) else {},
        payload.get("state") if isinstance(payload.get("state"), dict) else {},
        payload,
    ):
        val = source.get("item_entry")
        if val is not None:
            try:
                return int(val)
            except (TypeError, ValueError):
                return None
    return None


def _record_rollup(rollup: Any, kind: str) -> None:
    if rollup is None:
        return
    fn = getattr(rollup, "record", None)
    if callable(fn):
        try:
            fn(kind)
        except Exception:
            pass


def handle_v3_decide(
    payload: dict,
    *,
    budget_ledger: Any = None,
    provider_router: Any = None,
    llm_fn: Optional[Callable[[Dict[str, Any]], Any]] = None,
    chat_gate: Any = None,
    market_tracker: Any = None,
    rollup: Any = None,
) -> Tuple[int, Dict[str, Any]]:
    """Handle a /v3/decide request envelope and return (http_status, response_dict)."""
    start = time.perf_counter()

    if not isinstance(payload, dict):
        latency_ms = round((time.perf_counter() - start) * 1000.0, 3)
        fallback = build_local_drive_plan({}, reason="invalid_payload")
        _record_rollup(rollup, "decide_invalid_payload")
        return 400, {
            "mode": "local_drive",
            "ok": False,
            "from_fallback": True,
            "decision": fallback,
            "confidence": 0.0,
            "cost_usd": 0.0,
            "reason": "invalid_payload",
            "latency_ms": latency_ms,
        }

    bot = payload.get("bot") if isinstance(payload.get("bot"), dict) else {}
    state = payload.get("state") if isinstance(payload.get("state"), dict) else {}
    context = payload.get("context") if isinstance(payload.get("context"), dict) else {}
    interactive = bool(payload.get("interactive", False))

    mode = "local_drive"
    from_fallback = True
    cost_usd = 0.0
    confidence = 0.4
    reason = "no_llm_configured"
    decision: Dict[str, Any] = {}

    budget_ok, budget_reason = _check_budget(budget_ledger, payload)
    if not budget_ok:
        reason = budget_reason or "budget_exhausted"
        decision = build_local_drive_plan(payload, reason=reason)
    else:
        circuit_ok, circuit_reason = _check_circuit_breaker(provider_router)
        if not circuit_ok:
            reason = circuit_reason or "circuit_open"
            decision = build_local_drive_plan(payload, reason=reason)
        elif llm_fn is None:
            reason = "no_llm_configured"
            decision = build_local_drive_plan(payload, reason=reason)
        else:
            reservation_id: Optional[str] = None
            reservation_committed = False
            try_reserve = getattr(budget_ledger, "try_reserve", None) if budget_ledger is not None else None
            if callable(try_reserve):
                try:
                    est_usd = float(payload.get("estimated_usd", 0.001))
                except (TypeError, ValueError):
                    est_usd = 0.001
                prio = "interactive" if interactive else "autonomous"
                reservation_id = try_reserve(est_usd, priority_class=prio)
                if reservation_id is None:
                    reason = "paid_llm_paused" if _is_budget_paused(budget_ledger) else "budget_exhausted"
                    decision = build_local_drive_plan(payload, reason=reason)
            if not (callable(try_reserve) and reservation_id is None):
                try:
                    raw_result = llm_fn(payload)
                    is_valid, validated, val_reason = validate_llm_decision(raw_result)
                    if is_valid and validated is not None:
                        mode = "llm"
                        from_fallback = False
                        decision = validated
                        reason = "ok"
                        if isinstance(raw_result, dict):
                            try:
                                cost_usd = float(raw_result.get("cost_usd", 0.0) or 0.0)
                            except (TypeError, ValueError):
                                cost_usd = 0.0
                            try:
                                confidence = float(raw_result.get("confidence", 0.8) or 0.8)
                            except (TypeError, ValueError):
                                confidence = 0.8
                        else:
                            confidence = 0.8
                        if reservation_id is not None:
                            commit_fn = getattr(budget_ledger, "commit_reservation", None)
                            if callable(commit_fn):
                                meta = raw_result.get("_meta") if isinstance(raw_result, dict) and isinstance(raw_result.get("_meta"), dict) else {}
                                tokens = meta.get("tokens") if isinstance(meta.get("tokens"), dict) else {}
                                model_name = str(meta.get("model") or (raw_result.get("model") if isinstance(raw_result, dict) else "") or "default")
                                prompt_toks = _extract_int(tokens, "prompt", default=0)
                                completion_toks = _extract_int(tokens, "completion", default=0)
                                reasoning_toks = _extract_int(tokens, "reasoning", default=0)
                                bot_guid_val = _extract_int(bot, "guid", "bot_guid", default=0)
                                billed = commit_fn(
                                    reservation_id,
                                    model=model_name,
                                    prompt_tokens=prompt_toks,
                                    completion_tokens=completion_toks,
                                    reasoning_tokens=reasoning_toks,
                                    bot_guid=bot_guid_val,
                                )
                                reservation_committed = True
                                if cost_usd <= 0.0 and isinstance(billed, (int, float)) and billed > 0.0:
                                    cost_usd = float(billed)
                        _notify_provider(provider_router, success=True)
                    else:
                        reason = val_reason
                        decision = build_local_drive_plan(payload, reason=reason)
                        _notify_provider(provider_router, success=False)
                except Exception as exc:
                    reason = f"llm_error:{type(exc).__name__}"
                    decision = build_local_drive_plan(payload, reason=reason)
                    _notify_provider(provider_router, success=False)
                finally:
                    if reservation_id is not None and not reservation_committed:
                        release_fn = getattr(budget_ledger, "release_reservation", None)
                        if callable(release_fn):
                            try:
                                release_fn(reservation_id)
                            except Exception:
                                pass

    speech_blocked_reason: Optional[str] = None
    speech = decision.get("speech")
    if chat_gate is not None and isinstance(speech, str) and speech.strip():
        bot_guid = _extract_int(bot, "guid", "bot_guid", default=0)
        zone_id = _extract_int(state, "zone_id", "zone", default=_extract_int(context, "zone_id", "zone", default=0))
        channel = str(context.get("channel") or state.get("channel") or ("whisper" if interactive else "party"))
        humans_online = _extract_int(context, "humans_online", default=_extract_int(state, "humans_online", default=1))
        parent_depth = _extract_int(context, "parent_depth", default=0)
        allowed, gate_reason = chat_gate.allow_outbound(
            bot_guid,
            zone_id,
            speech,
            channel=channel,
            humans_online=humans_online,
            parent_depth=parent_depth,
        )
        if allowed:
            chat_gate.record_outbound(
                bot_guid,
                zone_id,
                speech,
                channel=channel,
                parent_depth=parent_depth,
            )
        else:
            decision["speech"] = ""
            speech_blocked_reason = gate_reason

    response: Dict[str, Any] = {
        "mode": mode,
        "ok": True,
        "from_fallback": from_fallback,
        "decision": decision,
        "confidence": confidence,
        "cost_usd": cost_usd,
        "reason": reason,
        "latency_ms": round((time.perf_counter() - start) * 1000.0, 3),
    }

    if speech_blocked_reason is not None:
        response["speech_blocked_reason"] = speech_blocked_reason

    if market_tracker is not None:
        item_entry = _extract_item_entry(payload, decision)
        if item_entry is not None:
            bias_fn = getattr(market_tracker, "pricing_bias_pct", None)
            if callable(bias_fn):
                response["pricing_bias_pct"] = int(bias_fn(item_entry))

    _record_rollup(rollup, f"decide_{mode}")
    return 200, response
