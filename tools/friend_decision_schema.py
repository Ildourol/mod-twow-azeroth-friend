"""Strict validation schema for LLM-produced AzerothFriend decisions.

Pure Python 3 standard library module with no external dependencies.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import json
import math
import re
from typing import Any

VALID_INTENTS: frozenset[str] = frozenset(
    {
        "continue",
        "quest",
        "grind",
        "gather",
        "dungeon",
        "raid",
        "battleground",
        "ah_errand",
        "social",
        "rest",
        "explore",
    }
)

VALID_STANCES: frozenset[str] = frozenset(
    {
        "balanced",
        "aggressive",
        "cautious",
        "economic",
        "social",
        "pvp_focused",
    }
)

_CONTROL_CHAR_RE = re.compile(r"[\x00-\x1f\x7f]")


@dataclass
class DecisionValidationResult:
    """Outcome of validating a raw LLM decision payload."""

    ok: bool
    data: dict[str, Any] = field(default_factory=dict)
    confidence: float = 0.0
    errors: list[str] = field(default_factory=list)
    fallback_reason: str = ""


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"Non-finite JSON constant rejected: {token}")


def _is_finite_number(value: Any) -> bool:
    if isinstance(value, bool):
        return False
    if isinstance(value, (int, float)):
        return math.isfinite(float(value))
    return False


def _scan_values(obj: Any, path: str, errors: list[str]) -> None:
    """Recursively reject NaN/Inf numbers and ASCII control characters."""
    if isinstance(obj, bool) or obj is None:
        return
    if isinstance(obj, float):
        if not math.isfinite(obj):
            errors.append(f"{path}: non-finite number ({obj})")
        return
    if isinstance(obj, str):
        if _CONTROL_CHAR_RE.search(obj):
            errors.append(f"{path}: contains control character")
        return
    if isinstance(obj, dict):
        for k, v in obj.items():
            if not isinstance(k, str):
                errors.append(f"{path}: non-string dict key")
                continue
            if _CONTROL_CHAR_RE.search(k):
                errors.append(f"{path}.{k}: key contains control character")
            _scan_values(v, f"{path}.{k}", errors)
        return
    if isinstance(obj, (list, tuple)):
        for idx, item in enumerate(obj):
            _scan_values(item, f"{path}[{idx}]", errors)


def validate_llm_decision(
    raw_obj: Any,
    *,
    require_confidence: bool = False,
    min_confidence: float = 0.70,
    max_speech_chars: int = 220,
    max_reason_chars: int = 240,
    max_pricing_bias_pct: int = 28,
) -> DecisionValidationResult:
    """Validate and normalize a raw LLM decision dict or JSON string.

    Checks:
    - Input must be a dict or a JSON string decoding to a dict.
    - Rejects NaN/Infinity/-Infinity and ASCII control characters.
    - Validates `intent` against VALID_INTENTS and `stance` against VALID_STANCES.
    - Enforces length limits on `speech` and `reason`.
    - Clamps `pricing_bias_pct` to [-max_pricing_bias_pct, +max_pricing_bias_pct].
    - Rejects when `confidence < min_confidence` or missing if `require_confidence=True`.
    """
    errors: list[str] = []
    fallback_reason = ""

    if isinstance(raw_obj, str):
        try:
            parsed = json.loads(raw_obj, parse_constant=_reject_json_constant)
        except ValueError as exc:
            msg = str(exc)
            reason = "non_finite_number" if "Non-finite" in msg else "invalid_json"
            return DecisionValidationResult(
                ok=False,
                data={},
                confidence=0.0,
                errors=[f"invalid JSON: {msg}"],
                fallback_reason=reason,
            )
    elif isinstance(raw_obj, dict):
        parsed = raw_obj
    else:
        return DecisionValidationResult(
            ok=False,
            data={},
            confidence=0.0,
            errors=[f"decision must be a dict or JSON object string, got {type(raw_obj).__name__}"],
            fallback_reason="non_dict_payload",
        )

    if not isinstance(parsed, dict):
        return DecisionValidationResult(
            ok=False,
            data={},
            confidence=0.0,
            errors=[f"decoded JSON must be an object/dict, got {type(parsed).__name__}"],
            fallback_reason="non_dict_json",
        )

    _scan_values(parsed, "root", errors)
    if any("non-finite" in e for e in errors):
        fallback_reason = "non_finite_number"

    data = dict(parsed)

    # Validate intent
    raw_intent = data.get("intent")
    if not isinstance(raw_intent, str):
        errors.append("intent: missing or non-string")
        if not fallback_reason:
            fallback_reason = "invalid_intent"
    else:
        norm_intent = raw_intent.strip().lower()
        if norm_intent not in VALID_INTENTS:
            errors.append(f"intent: unknown intent '{raw_intent}'")
            if not fallback_reason:
                fallback_reason = "invalid_intent"
        else:
            data["intent"] = norm_intent

    # Validate stance (optional; defaults to 'balanced' if omitted)
    if "stance" in data and data["stance"] is not None:
        raw_stance = data["stance"]
        if not isinstance(raw_stance, str):
            errors.append("stance: must be a string")
            if not fallback_reason:
                fallback_reason = "invalid_stance"
        else:
            norm_stance = raw_stance.strip().lower()
            if norm_stance not in VALID_STANCES:
                errors.append(f"stance: unknown stance '{raw_stance}'")
                if not fallback_reason:
                    fallback_reason = "invalid_stance"
            else:
                data["stance"] = norm_stance
    else:
        data["stance"] = "balanced"

    # Validate speech
    if "speech" in data and data["speech"] is not None:
        speech = data["speech"]
        if not isinstance(speech, str):
            errors.append("speech: must be a string")
        elif len(speech) > max_speech_chars:
            errors.append(f"speech: length {len(speech)} exceeds max {max_speech_chars}")
            if not fallback_reason:
                fallback_reason = "speech_too_long"

    # Validate reason
    if "reason" in data and data["reason"] is not None:
        reason_text = data["reason"]
        if not isinstance(reason_text, str):
            errors.append("reason: must be a string")
        elif len(reason_text) > max_reason_chars:
            errors.append(f"reason: length {len(reason_text)} exceeds max {max_reason_chars}")
            if not fallback_reason:
                fallback_reason = "reason_too_long"

    # Clamp pricing_bias_pct
    bias_limit = abs(int(max_pricing_bias_pct))
    if "pricing_bias_pct" in data and data["pricing_bias_pct"] is not None:
        raw_bias = data["pricing_bias_pct"]
        if not _is_finite_number(raw_bias):
            errors.append("pricing_bias_pct: must be a finite number")
        else:
            clamped = max(-bias_limit, min(bias_limit, float(raw_bias)))
            data["pricing_bias_pct"] = int(clamped) if isinstance(raw_bias, int) else clamped

    # Validate confidence
    confidence = 0.0
    if "confidence" in data and data["confidence"] is not None:
        raw_conf = data["confidence"]
        if not _is_finite_number(raw_conf):
            errors.append("confidence: must be a finite number")
            if not fallback_reason:
                fallback_reason = "invalid_confidence"
        else:
            confidence = float(raw_conf)
            if confidence < 0.0 or confidence > 1.0:
                errors.append(f"confidence: {confidence} out of range [0.0, 1.0]")
                if not fallback_reason:
                    fallback_reason = "invalid_confidence"
            elif confidence < min_confidence:
                errors.append(f"confidence: {confidence:.3f} below threshold {min_confidence:.3f}")
                if not fallback_reason:
                    fallback_reason = "low_confidence"
            data["confidence"] = confidence
    elif require_confidence:
        errors.append("confidence: missing required field")
        if not fallback_reason:
            fallback_reason = "missing_confidence"

    ok = not errors
    if not ok and not fallback_reason:
        fallback_reason = "validation_error"

    return DecisionValidationResult(
        ok=ok,
        data=data if ok else {},
        confidence=confidence,
        errors=errors,
        fallback_reason="" if ok else fallback_reason,
    )
