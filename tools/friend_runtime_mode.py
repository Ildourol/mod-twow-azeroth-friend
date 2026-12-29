"""Pure-stdlib runtime mode configuration mirroring C++ RuntimeModeConfig."""

from __future__ import annotations

from dataclasses import dataclass, field
from enum import Enum
from typing import Any, Dict, Mapping, Tuple

GLOBAL_CONFIG_KEY = "AzerothFriend.RuntimeMode"


class BackendMode(str, Enum):
    NATIVE = "native"
    PYTHON = "python"
    HYBRID = "hybrid"
    LOCAL = "local"


class SubsystemBackend(str, Enum):
    INHERIT = "inherit"
    NATIVE = "native"
    PYTHON = "python"
    LOCAL = "local"


SUBSYSTEMS: Tuple[str, ...] = (
    "llm_planning",
    "v3_decide",
    "budget_ledger",
    "circuit_breaker",
    "chat_guard",
    "market_ewma",
    "drives",
    "world_orchestrator",
    "event_logs",
    "whisper_privacy",
)

CONFIG_KEY_MAP: Dict[str, str] = {
    "llm_planning": "AzerothFriend.Mode.LlmPlanning",
    "v3_decide": "AzerothFriend.Mode.V3Decide",
    "budget_ledger": "AzerothFriend.Mode.BudgetLedger",
    "circuit_breaker": "AzerothFriend.Mode.CircuitBreaker",
    "chat_guard": "AzerothFriend.Mode.ChatGuard",
    "market_ewma": "AzerothFriend.Mode.MarketEwma",
    "drives": "AzerothFriend.Mode.Drives",
    "world_orchestrator": "AzerothFriend.Mode.WorldOrchestrator",
    "event_logs": "AzerothFriend.Mode.EventLogs",
    "whisper_privacy": "AzerothFriend.Mode.WhisperPrivacy",
}

_BACKEND_MODE_BY_VALUE: Dict[str, BackendMode] = {m.value: m for m in BackendMode}
_SUBSYSTEM_BACKEND_BY_VALUE: Dict[str, SubsystemBackend] = {
    m.value: m for m in SubsystemBackend
}


def parse_backend_mode(
    raw: Any, fallback: BackendMode = BackendMode.NATIVE
) -> BackendMode:
    """Parse a raw value into a BackendMode, returning fallback on invalid input."""
    if isinstance(raw, BackendMode):
        return raw
    if raw is None:
        return fallback
    token = str(raw).strip().lower()
    return _BACKEND_MODE_BY_VALUE.get(token, fallback)


def parse_subsystem_backend(
    raw: Any, fallback: SubsystemBackend = SubsystemBackend.INHERIT
) -> SubsystemBackend:
    """Parse a raw value into a SubsystemBackend, returning fallback on invalid input."""
    if isinstance(raw, SubsystemBackend):
        return raw
    if raw is None:
        return fallback
    token = str(raw).strip().lower()
    return _SUBSYSTEM_BACKEND_BY_VALUE.get(token, fallback)


@dataclass
class RuntimeModeConfig:
    """Runtime execution backend selector for AzerothFriend subsystems."""

    global_mode: BackendMode = BackendMode.NATIVE
    overrides: Dict[str, SubsystemBackend] = field(default_factory=dict)

    def resolve(self, subsystem: str) -> BackendMode:
        """Resolve the effective BackendMode for a subsystem (never returns HYBRID)."""
        override = self.overrides.get(subsystem, SubsystemBackend.INHERIT)
        if override == SubsystemBackend.NATIVE:
            return BackendMode.NATIVE
        if override == SubsystemBackend.PYTHON:
            return BackendMode.PYTHON
        if override == SubsystemBackend.LOCAL:
            return BackendMode.LOCAL
        if self.global_mode == BackendMode.HYBRID:
            return BackendMode.NATIVE
        return self.global_mode

    def should_run_python(self, subsystem: str) -> bool:
        return self.resolve(subsystem) == BackendMode.PYTHON

    def should_run_local(self, subsystem: str) -> bool:
        return self.resolve(subsystem) == BackendMode.LOCAL

    def should_run_native(self, subsystem: str) -> bool:
        return self.resolve(subsystem) == BackendMode.NATIVE

    @classmethod
    def from_mapping(cls, cfg: Mapping[str, Any]) -> RuntimeModeConfig:
        """Build a RuntimeModeConfig from an AzerothFriend config mapping."""
        global_mode = parse_backend_mode(
            cfg.get(GLOBAL_CONFIG_KEY, BackendMode.NATIVE.value),
            fallback=BackendMode.NATIVE,
        )
        overrides: Dict[str, SubsystemBackend] = {}
        for subsystem, key in CONFIG_KEY_MAP.items():
            parsed = parse_subsystem_backend(
                cfg.get(key, SubsystemBackend.INHERIT.value),
                fallback=SubsystemBackend.INHERIT,
            )
            if parsed != SubsystemBackend.INHERIT:
                overrides[subsystem] = parsed
        return cls(global_mode=global_mode, overrides=overrides)

    def snapshot(self) -> Dict[str, str]:
        """Return a JSON-safe map of global mode and resolved mode per subsystem."""
        out: Dict[str, str] = {"global": self.global_mode.value}
        for subsystem in SUBSYSTEMS:
            out[subsystem] = self.resolve(subsystem).value
        return out
