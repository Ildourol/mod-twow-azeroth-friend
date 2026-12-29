"""Pure-stdlib HTTP error classification, circuit breaker, and ordered provider failover router."""

from __future__ import annotations

import math
import socket
import threading
import time
import urllib.error
from typing import Any, Dict, List, Optional, Tuple


_STATUS_CATEGORIES: Dict[int, str] = {
    401: "auth_error",
    402: "quota_exceeded",
    403: "forbidden",
    404: "not_found",
    429: "rate_limited",
}

_AUTH_STATUS_CODES = {401, 402, 403}


def _category_for_status(status: int) -> str:
    if status in _STATUS_CATEGORIES:
        return _STATUS_CATEGORIES[status]
    if 500 <= status <= 599:
        return "server_error"
    if 400 <= status <= 499:
        return "client_error"
    return "http_error"


def _extract_status_code(exc_or_status: Any) -> Optional[int]:
    if isinstance(exc_or_status, bool) or exc_or_status is None:
        return None
    if isinstance(exc_or_status, int):
        return exc_or_status

    for attr in ("status_code", "code"):
        val = getattr(exc_or_status, attr, None)
        if isinstance(val, int) and not isinstance(val, bool) and 100 <= val <= 599:
            return val

    response = getattr(exc_or_status, "response", None)
    if response is not None:
        val = getattr(response, "status_code", None)
        if isinstance(val, int) and not isinstance(val, bool) and 100 <= val <= 599:
            return val

    return None


def classify_http_error(exc_or_status: Any) -> Tuple[Optional[int], str]:
    """Classify an HTTP status code or exception into (status_code_or_none, category)."""
    status = _extract_status_code(exc_or_status)
    if status is not None:
        return status, _category_for_status(status)

    if isinstance(exc_or_status, (TimeoutError, socket.timeout)):
        return None, "timeout"

    if isinstance(exc_or_status, (ConnectionError, urllib.error.URLError)):
        reason = getattr(exc_or_status, "reason", None)
        if isinstance(reason, (TimeoutError, socket.timeout)):
            return None, "timeout"
        return None, "network_error"

    if isinstance(exc_or_status, OSError):
        return None, "network_error"

    if isinstance(exc_or_status, BaseException):
        cls_name = type(exc_or_status).__name__.lower()
        msg = str(exc_or_status).lower()
        combined = f"{cls_name} {msg}"
        if "timeout" in combined or "timed out" in combined:
            return None, "timeout"
        if any(
            token in combined
            for token in (
                "connection",
                "network",
                "dns",
                "refused",
                "reset by peer",
                "unreachable",
                "broken pipe",
                "getaddrinfo",
            )
        ):
            return None, "network_error"

    return None, "unknown_error"


class ProviderBreaker:
    """Thread-safe circuit breaker for a single LLM provider with exponential and auth backoff."""

    def __init__(
        self,
        name: str,
        base_backoff_s: float = 30.0,
        max_backoff_s: float = 900.0,
        auth_backoff_s: float = 3600.0,
    ) -> None:
        self._lock = threading.RLock()
        self.name = str(name)
        self.base_backoff_s = max(0.0, float(base_backoff_s))
        self.max_backoff_s = max(self.base_backoff_s, float(max_backoff_s))
        self.auth_backoff_s = max(0.0, float(auth_backoff_s))

        self._state = "closed"
        self._consecutive_failures = 0
        self._failure_count = 0
        self._success_count = 0
        self._open_until = 0.0
        self._probe_in_flight = False
        self._last_error_status: Optional[int] = None
        self._last_error_category: Optional[str] = None

    @staticmethod
    def _now(now: Optional[float]) -> float:
        return time.monotonic() if now is None else float(now)

    def allow_request(self, now: Optional[float] = None) -> bool:
        """Return True if a request (or single half-open recovery probe) is allowed."""
        current = self._now(now)
        with self._lock:
            if self._state == "closed":
                return True

            if self._state == "open":
                if current >= self._open_until:
                    self._state = "half_open"
                    self._probe_in_flight = True
                    return True
                return False

            # half_open: allow at most one probe at a time
            if not self._probe_in_flight:
                self._probe_in_flight = True
                return True
            return False

    def record_success(self) -> None:
        """Record a successful provider response and close the breaker."""
        with self._lock:
            self._state = "closed"
            self._consecutive_failures = 0
            self._success_count += 1
            self._open_until = 0.0
            self._probe_in_flight = False
            self._last_error_status = None
            self._last_error_category = None

    def record_failure(
        self,
        http_status: Any = None,
        retry_after_s: Optional[float] = None,
        now: Optional[float] = None,
    ) -> None:
        """Record a failed provider response and open the breaker for the computed backoff."""
        current = self._now(now)
        status: Optional[int] = None
        category: Optional[str] = None
        if http_status is not None:
            status, category = classify_http_error(http_status)

        with self._lock:
            self._failure_count += 1
            self._consecutive_failures += 1
            self._last_error_status = status
            self._last_error_category = category

            backoff_s: float
            if retry_after_s is not None and math.isfinite(float(retry_after_s)) and float(retry_after_s) >= 0.0:
                backoff_s = float(retry_after_s)
            elif status in _AUTH_STATUS_CODES:
                backoff_s = self.auth_backoff_s
            else:
                exponent = max(0, self._consecutive_failures - 1)
                backoff_s = min(self.max_backoff_s, self.base_backoff_s * (2.0 ** exponent))

            self._state = "open"
            self._probe_in_flight = False
            self._open_until = current + backoff_s

    def snapshot(self, now: Optional[float] = None) -> Dict[str, Any]:
        """Return a JSON-safe snapshot of breaker state without consuming a half-open probe."""
        current = self._now(now)
        with self._lock:
            effective_state = self._state
            if effective_state == "open" and current >= self._open_until:
                effective_state = "half_open"

            retry_in_s = 0.0
            if effective_state == "open":
                retry_in_s = max(0.0, self._open_until - current)

            return {
                "name": self.name,
                "state": effective_state,
                "consecutive_failures": self._consecutive_failures,
                "failure_count": self._failure_count,
                "success_count": self._success_count,
                "open_until": self._open_until,
                "retry_in_s": round(retry_in_s, 3),
                "last_error_status": self._last_error_status,
                "last_error_category": self._last_error_category,
                "probe_in_flight": self._probe_in_flight,
            }


class ProviderRouter:
    """Ordered failover router selecting the first healthy provider."""

    def __init__(self, providers: List[Tuple[str, object]]) -> None:
        self._providers: List[Tuple[str, object]] = list(providers)

    @staticmethod
    def _resolve_breaker(provider: object) -> Any:
        if hasattr(provider, "allow_request"):
            return provider
        return getattr(provider, "breaker", None)

    def next_available(self, now: Optional[float] = None) -> Optional[Tuple[str, object]]:
        """Return the first (name, provider) pair whose breaker allows a request, or None."""
        for name, provider in self._providers:
            target = self._resolve_breaker(provider)
            if target is None:
                return (name, provider)
            if target.allow_request(now=now):
                return (name, provider)
        return None

    def status(self, now: Optional[float] = None) -> List[Dict[str, Any]]:
        """Return ordered status snapshots for all configured providers."""
        statuses: List[Dict[str, Any]] = []
        for name, provider in self._providers:
            target = self._resolve_breaker(provider)
            if target is not None and hasattr(target, "snapshot"):
                snap = dict(target.snapshot(now=now))
                snap.setdefault("name", name)
                statuses.append(snap)
            else:
                statuses.append({"name": name, "state": "closed"})
        return statuses
