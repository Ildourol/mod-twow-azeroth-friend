"""Opt-in JSONL run trace writer (bt-trace v1) and summary generator.

Disabled by default (AzerothFriend.Trace.Enable = 0). Only records capabilities
actually observed by the Python bridge and LiveStateCache (never fabricates
missing C++ telemetry such as facing, moving, or mob threat lists).
"""

from __future__ import annotations

import json
import os
import re
import threading
import time
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence

SCHEMA = "bt-trace"
VERSION = 1
PRODUCER = "azeroth-friend"

DEFAULT_DIR = "traces"
DEFAULT_MAX_BYTES = 32 * 1024 * 1024
DEFAULT_FRAME_EVERY_MS = 1000
DEFAULT_KEEP = 200
EVENT_RESERVE_DIVISOR = 4

_RUN_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")


def valid_run_id(run_id: str) -> bool:
    """Return True if run_id is safe as a single filename stem (no traversal)."""
    if not isinstance(run_id, str) or not run_id:
        return False
    if ".." in run_id or "/" in run_id or "\\" in run_id:
        return False
    return bool(_RUN_ID_RE.match(run_id))


def new_run_id(prefix: str = "run") -> str:
    """Generate a timestamped run ID valid under valid_run_id()."""
    safe_prefix = re.sub(r"[^A-Za-z0-9_-]+", "-", (prefix or "run").strip()) or "run"
    stamp = time.strftime("%Y%m%d-%H%M%S", time.gmtime())
    candidate = f"{safe_prefix}-{stamp}-{os.getpid()}"
    return candidate[:64]


def default_caps() -> Dict[str, bool]:
    """Capabilities honestly supported by mod-twow-azeroth-friend's Python bridge."""
    return {
        "orders": True,
        "feed": True,
        "partylist": True,
        "facing": False,
        "moving": False,
        "threat": False,
        "walks": False,
    }


def _prune_old_traces(trace_dir: Path, keep: int, current_stem: str) -> int:
    """Remove oldest .jsonl (and paired .summary.json) beyond `keep` files."""
    if keep <= 0 or not trace_dir.exists():
        return 0
    files = sorted(
        (p for p in trace_dir.glob("*.jsonl") if p.stem != current_stem),
        key=lambda p: p.stat().st_mtime,
    )
    excess = len(files) - max(0, keep - 1)
    removed = 0
    for old_path in files[: max(0, excess)]:
        try:
            old_path.unlink(missing_ok=True)
            summary_path = old_path.with_suffix(".summary.json")
            summary_path.unlink(missing_ok=True)
            removed += 1
        except OSError:
            pass
    return removed


class TraceWriter:
    """Thread-safe, bounded JSONL trace writer gated by `enabled`."""

    def __init__(
        self,
        enabled: bool = False,
        trace_dir: str | Path = DEFAULT_DIR,
        run_id: Optional[str] = None,
        max_bytes: int = DEFAULT_MAX_BYTES,
        frame_every_ms: int = DEFAULT_FRAME_EVERY_MS,
        keep: int = DEFAULT_KEEP,
        src: str = PRODUCER,
        caps: Optional[Dict[str, bool]] = None,
    ) -> None:
        self.enabled = bool(enabled)
        self.trace_dir = Path(trace_dir or DEFAULT_DIR)
        self.run_id = run_id or new_run_id()
        self.max_bytes = max(4096, int(max_bytes or DEFAULT_MAX_BYTES))
        self.frame_every_ms = max(50, int(frame_every_ms or DEFAULT_FRAME_EVERY_MS))
        self.keep = int(keep)
        self.src = src or PRODUCER
        self.caps = dict(default_caps())
        if caps:
            self.caps.update({str(k): bool(v) for k, v in caps.items()})

        self._lock = threading.Lock()
        self._fp: Optional[Any] = None
        self._path: Optional[Path] = None
        self._t0_ms: int = 0
        self._last_frame_ms: int = -1
        self._bytes: int = 0
        self._frames: int = 0
        self._events: int = 0
        self._drop_f: int = 0
        self._drop_e: int = 0
        self._trunc: bool = False
        self._no_events: bool = False
        self._closed: bool = False

    @property
    def path(self) -> Optional[Path]:
        return self._path

    def open(self) -> Optional[Path]:
        """Open the trace file and write the header record if enabled."""
        if not self.enabled:
            return None
        with self._lock:
            if self._fp is not None or self._closed:
                return self._path
            if not valid_run_id(self.run_id):
                raise ValueError(f"Invalid trace run_id: {self.run_id!r}")
            self.trace_dir.mkdir(parents=True, exist_ok=True)
            candidate = self.trace_dir / f"{self.run_id}.jsonl"
            flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL
            try:
                fd = os.open(str(candidate), flags, 0o644)
            except FileExistsError:
                # Append microsecond suffix if same second + pid collides
                self.run_id = f"{self.run_id[:54]}-{int(time.time() * 1000) % 100000}"
                candidate = self.trace_dir / f"{self.run_id}.jsonl"
                fd = os.open(str(candidate), flags, 0o644)
            self._fp = os.fdopen(fd, "w", encoding="utf-8")
            self._path = candidate
            self._t0_ms = int(time.time() * 1000)
            if self.keep > 0:
                _prune_old_traces(self.trace_dir, self.keep, self.run_id)
            self._write_record_locked(
                {
                    "schema": SCHEMA,
                    "v": VERSION,
                    "kind": "header",
                    "run": self.run_id,
                    "t0": self._t0_ms,
                    "interval_ms": self.frame_every_ms,
                    "max_bytes": self.max_bytes,
                    "src": self.src,
                    "caps": self.caps,
                }
            )
            return self._path

    def _rel_ms(self, t_ms: Optional[int] = None) -> int:
        now_ms = int(time.time() * 1000) if t_ms is None else int(t_ms)
        return max(0, now_ms - self._t0_ms)

    def _write_record_locked(self, record: Dict[str, Any]) -> int:
        if self._fp is None:
            return 0
        line = json.dumps(record, separators=(",", ":"), ensure_ascii=False) + "\n"
        encoded_len = len(line.encode("utf-8"))
        self._fp.write(line)
        self._fp.flush()
        self._bytes += encoded_len
        return encoded_len

    def write_frame(self, bots: Sequence[Dict[str, Any]], t_ms: Optional[int] = None) -> bool:
        """Write a throttled frame record if enabled and within byte budget."""
        if not self.enabled:
            return False
        with self._lock:
            if self._fp is None or self._closed:
                return False
            rel = self._rel_ms(t_ms)
            effective_interval = self.frame_every_ms
            if self._bytes >= self.max_bytes // 2:
                effective_interval *= 3
            if self._last_frame_ms >= 0 and (rel - self._last_frame_ms) < effective_interval:
                return False
            if self._bytes >= self.max_bytes:
                self._trunc = True
                self._drop_f += 1
                return False

            norm_bots: List[Dict[str, Any]] = []
            for bot in bots:
                entry: Dict[str, Any] = {
                    "g": str(bot.get("g", bot.get("guid", ""))),
                    "hp": bot.get("hp", bot.get("health_pct", 100)),
                    "pow": bot.get("pow", bot.get("power_pct", 100)),
                    "combat": bool(bot.get("combat", bot.get("in_combat", False))),
                    "alive": bool(bot.get("alive", (bot.get("hp", bot.get("health_pct", 100)) or 0) > 0)),
                    "lead": bool(bot.get("lead", False)),
                }
                if bot.get("x") is not None and bot.get("y") is not None:
                    entry["x"] = float(bot["x"])
                    entry["y"] = float(bot["y"])
                    entry["z"] = float(bot.get("z", 0.0) or 0.0)
                else:
                    entry["no_pos"] = True
                if bot.get("map_id") is not None:
                    entry["map_id"] = int(bot["map_id"])
                if bot.get("orientation") is not None:
                    entry["orientation"] = float(bot["orientation"])
                norm_bots.append(entry)

            self._write_record_locked(
                {
                    "schema": SCHEMA,
                    "v": VERSION,
                    "kind": "frame",
                    "t": rel,
                    "bots": norm_bots,
                }
            )
            self._last_frame_ms = rel
            self._frames += 1
            return True

    def write_event(
        self,
        ev: str,
        data: Optional[Dict[str, Any]] = None,
        t_ms: Optional[int] = None,
    ) -> bool:
        """Write an event record if enabled and within event reserve budget."""
        if not self.enabled:
            return False
        with self._lock:
            if self._fp is None or self._closed:
                return False
            event_limit = self.max_bytes + (self.max_bytes // EVENT_RESERVE_DIVISOR)
            if self._bytes >= event_limit:
                self._no_events = True
                self._drop_e += 1
                return False
            record: Dict[str, Any] = {
                "schema": SCHEMA,
                "v": VERSION,
                "kind": "event",
                "t": self._rel_ms(t_ms),
                "ev": str(ev),
            }
            if data:
                record["data"] = dict(data)
            self._write_record_locked(record)
            self._events += 1
            return True

    def close(
        self,
        end_data: Optional[Dict[str, Any]] = None,
        oracles: Optional[Sequence[Dict[str, Any]]] = None,
        summary: Optional[Dict[str, Any]] = None,
        t_ms: Optional[int] = None,
    ) -> Optional[Path]:
        """Write end/oracle records, close the JSONL file, and write .summary.json."""
        if not self.enabled:
            return None
        with self._lock:
            if self._closed or self._fp is None:
                return self._path
            rel = self._rel_ms(t_ms)
            end_rec: Dict[str, Any] = {
                "schema": SCHEMA,
                "v": VERSION,
                "kind": "end",
                "t": rel,
                "frames": self._frames,
                "events": self._events,
                "drop_f": self._drop_f,
                "drop_e": self._drop_e,
                "trunc": self._trunc,
            }
            if end_data:
                end_rec["data"] = dict(end_data)
            self._write_record_locked(end_rec)

            for oracle in oracles or ():
                self._write_record_locked(
                    {
                        "schema": SCHEMA,
                        "v": VERSION,
                        "kind": "oracle",
                        "t": rel,
                        "check": str(oracle.get("check", "")),
                        "verdict": str(oracle.get("verdict", "na")),
                        "detail": oracle.get("detail", ""),
                    }
                )

            self._fp.close()
            self._fp = None
            self._closed = True

            summary_path = self._path.with_suffix(".summary.json")
            summary_payload = {
                "schema": SCHEMA,
                "v": VERSION,
                "run": self.run_id,
                "t0": self._t0_ms,
                "duration_ms": rel,
                "frames": self._frames,
                "events": self._events,
                "drop_f": self._drop_f,
                "drop_e": self._drop_e,
                "trunc": self._trunc,
                "caps": self.caps,
            }
            if summary is not None:
                summary_payload["score"] = summary
            tmp_path = summary_path.with_suffix(".summary.json.tmp")
            tmp_path.write_text(json.dumps(summary_payload, indent=2), encoding="utf-8")
            os.replace(str(tmp_path), str(summary_path))
            return summary_path


def project_livestate_bot(
    bot_guid: int,
    state: Dict[str, Any],
    bot_info: Optional[Dict[str, Any]] = None,
) -> Optional[Dict[str, Any]]:
    """Project observed LiveStateCache fields for one bot into a trace frame entry.

    Returns None when live state or vitals are absent. Never fabricates missing
    C++ telemetry such as facing, moving, or mob threat lists.
    """
    if not isinstance(state, dict) or not state.get("live_state"):
        return None
    if state.get("health_pct") is None:
        return None

    hp = int(state["health_pct"])
    entry: Dict[str, Any] = {
        "g": str(bot_guid),
        "hp": hp,
    }
    if state.get("power_pct") is not None:
        entry["pow"] = int(state["power_pct"])
    if state.get("in_combat") is not None:
        entry["combat"] = bool(state["in_combat"])
    if state.get("is_dead") is not None:
        entry["alive"] = not bool(state["is_dead"])
    elif state.get("alive") is not None:
        entry["alive"] = bool(state["alive"])
    else:
        entry["alive"] = hp > 0

    lead = False
    if "lead" in state:
        lead = bool(state["lead"])
    elif bot_info and "lead" in bot_info:
        lead = bool(bot_info["lead"])
    entry["lead"] = lead

    pos_x = state.get("pos_x")
    pos_y = state.get("pos_y")
    if pos_x is not None and pos_y is not None:
        entry["x"] = float(pos_x)
        entry["y"] = float(pos_y)
        if state.get("pos_z") is not None:
            entry["z"] = float(state["pos_z"])
    if state.get("map_id") is not None:
        entry["map_id"] = int(state["map_id"])
    if state.get("orientation") is not None:
        entry["orientation"] = float(state["orientation"])
    return entry


def capture_livestate_frame(
    trace_writer: Optional[TraceWriter],
    live_state_cache: Any,
    registered_bots: Dict[int, Dict[str, Any]],
    now_monotonic: Optional[float] = None,
    t_ms: Optional[int] = None,
) -> bool:
    """Sample fresh LiveState for owned/registered bots into `trace_writer`.

    Skips disabled writers, unowned cache entries, stale/unfresh bots, and
    incomplete states lacking observed vitals.
    """
    if trace_writer is None or not trace_writer.enabled:
        return False
    if live_state_cache is None or not registered_bots:
        return False

    bots_payload: List[Dict[str, Any]] = []
    for bot_guid in sorted(registered_bots):
        if not live_state_cache.is_fresh(bot_guid, now=now_monotonic):
            continue
        state = live_state_cache.snapshot(bot_guid, now=now_monotonic)
        if not state:
            continue
        projected = project_livestate_bot(bot_guid, state, registered_bots.get(bot_guid))
        if projected is not None:
            bots_payload.append(projected)

    if not bots_payload:
        return False
    return trace_writer.write_frame(bots_payload, t_ms=t_ms)
