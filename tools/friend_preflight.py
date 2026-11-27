#!/usr/bin/env python3
"""Read-only preflight / operator doctor for AzerothFriend.

Adapted from turtle-agent/internal/preflight:
- Strictly read-only: never writes config, DB, or leases, and never exposes secrets.
- Stable statuses: OK, WARN, FAIL.
- Stable exit codes: 0 = all OK, 1 = warnings only, 2 = one or more FAILs.
"""

import argparse
import ipaddress
import json
import os
import socket
import sys
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Tuple

OK = "OK"
WARN = "WARN"
FAIL = "FAIL"


def is_loopback_host(host: str) -> bool:
    """Return True if host (without port) is localhost or a loopback IP literal."""
    raw = str(host or "").strip()
    if raw.startswith("[") and raw.endswith("]"):
        raw = raw[1:-1]
    if not raw:
        return False
    if raw.lower() == "localhost":
        return True
    try:
        return ipaddress.ip_address(raw).is_loopback
    except ValueError:
        return False


def _flag(val: Any, default: bool = False) -> bool:
    if val is None:
        return default
    return str(val).strip().lower() in ("1", "true", "yes", "on")


@dataclass
class PreflightResult:
    check: str
    status: str
    subject: str
    detail: str
    fix: str = ""

    def to_dict(self) -> Dict[str, Any]:
        out: Dict[str, Any] = {
            "check": self.check,
            "status": self.status,
            "subject": self.subject,
            "detail": self.detail,
        }
        if self.fix:
            out["fix"] = self.fix
        return out


@dataclass
class PreflightReport:
    results: List[PreflightResult] = field(default_factory=list)

    def add(self, status: str, check: str, subject: str, detail: str, fix: str = "") -> None:
        self.results.append(PreflightResult(check=check, status=status, subject=subject, detail=detail, fix=fix))

    def counts(self) -> Tuple[int, int]:
        warns = sum(1 for r in self.results if r.status == WARN)
        fails = sum(1 for r in self.results if r.status == FAIL)
        return warns, fails

    def exit_code(self) -> int:
        warns, fails = self.counts()
        if fails > 0:
            return 2
        if warns > 0:
            return 1
        return 0

    def to_dict(self) -> Dict[str, Any]:
        warns, fails = self.counts()
        return {
            "status": FAIL if fails > 0 else (WARN if warns > 0 else OK),
            "exit_code": self.exit_code(),
            "warnings": warns,
            "failures": fails,
            "results": [r.to_dict() for r in self.results],
        }

    def format_text(self) -> str:
        lines = []
        for r in self.results:
            line = f"[{r.status}] {r.check} ({r.subject}): {r.detail}"
            if r.fix:
                line += f" | Fix: {r.fix}"
            lines.append(line)
        warns, fails = self.counts()
        lines.append(f"Summary: {len(self.results)} checks, {warns} warning(s), {fails} failure(s)")
        return "\n".join(lines)


def run_preflight(
    config: Optional[Dict[str, str]] = None,
    config_path: Optional[str] = None,
    db_mgr: Optional[Any] = None,
    live_state: Optional[Any] = None,
    check_live_tcp: bool = False,
) -> PreflightReport:
    """Run read-only preflight checks without mutating state or leaking secrets."""
    report = PreflightReport()

    # 1. Config loading & transport security checks
    if config is None and config_path:
        if not os.path.isfile(config_path):
            report.add(FAIL, "1 config", config_path, "Config file does not exist",
                       "Provide a valid --config path or stage conf/mod-twow-azeroth-friend.conf")
            return report
        from friend_db import parse_conf_file
        try:
            config = parse_conf_file(config_path)
            report.add(OK, "1 config", config_path, f"Loaded {len(config)} config key(s)")
        except Exception as err:
            report.add(FAIL, "1 config", config_path, f"Failed to parse config: {err}",
                       "Fix syntax errors in the .conf file")
            return report
    elif config is not None:
        report.add(OK, "1 config", config_path or "memory", f"Loaded {len(config)} config key(s)")
    else:
        report.add(WARN, "1 config", "none", "No config provided; checking static artifacts only",
                   "Pass --config <path> for full config validation")
        config = {}

    if config:
        raw_native = config.get("AzerothFriend.NativeMode.Enable")
        if raw_native is None:
            report.add(
                WARN,
                "0 planner_mode",
                "AzerothFriend.NativeMode.Enable",
                "AzerothFriend.NativeMode.Enable not set (C++ defaults to NativeMode.Enable = 1)",
                "Set AzerothFriend.NativeMode.Enable = 0 for Python-only bridge mode",
            )
        elif _flag(raw_native, True):
            report.add(
                FAIL,
                "0 planner_mode",
                "AzerothFriend.NativeMode.Enable",
                "Native C++ planner is enabled (1), which conflicts with the Python bridge",
                "Set AzerothFriend.NativeMode.Enable = 0 and AzerothFriend.LiveState.Enable = 1 for Python-only mode",
            )
        else:
            report.add(
                OK,
                "0 planner_mode",
                "AzerothFriend.NativeMode.Enable",
                "Python-only bridge mode selected (NativeMode.Enable=0)",
            )

    sql_compat = _flag(config.get("AzerothFriend.Context.SqlCompatibilityMode"), False)
    live_enable = _flag(config.get("AzerothFriend.LiveState.Enable"), False)
    live_secret_set = bool(str(config.get("AzerothFriend.LiveState.Secret") or "").strip())
    if not sql_compat and not (live_enable and live_secret_set) and config:
        report.add(FAIL, "2 livestate_config", "AzerothFriend.LiveState",
                   f"RAM-first transport required when SqlCompatibilityMode=0 (Enable={live_enable}, secret_set={live_secret_set})",
                   "Set a non-empty AzerothFriend.LiveState.Secret or enable SqlCompatibilityMode=1")
    else:
        report.add(OK, "2 livestate_config", "AzerothFriend.LiveState",
                   f"Mode={'SQL-compat' if sql_compat else 'RAM-first'} (Enable={live_enable}, secret_set={live_secret_set})")

    # 3. RPC loopback & auth check (never leak token)
    rpc_host = str(config.get("AzerothFriend.Rpc.Host", "127.0.0.1")).strip()
    rpc_token_set = bool(str(config.get("AzerothFriend.Rpc.AuthToken") or "").strip())
    if not is_loopback_host(rpc_host):
        report.add(FAIL, "3 rpc_bind", rpc_host, "RPC host is not a loopback address",
                   "Set AzerothFriend.Rpc.Host = 127.0.0.1")
    else:
        report.add(OK, "3 rpc_bind", rpc_host,
                   f"Loopback RPC bind verified (bearer_auth={'enabled' if rpc_token_set else 'off'})")

    # 4. Offline data catalogs & Spell.dbc
    tools_dir = os.path.dirname(os.path.abspath(__file__))
    world_cat = os.path.join(tools_dir, "data", "world_catalog.json")
    spell_cat = os.path.join(tools_dir, "data", "spell_catalog.json")
    if os.path.isfile(world_cat):
        report.add(OK, "4 catalogs", "world_catalog.json", "Present")
    else:
        report.add(WARN, "4 catalogs", "world_catalog.json", "Missing tools/data/world_catalog.json",
                   "Run tools/generate_catalogs.py to generate offline zone/map catalog")

    if os.path.isfile(spell_cat):
        report.add(OK, "4 catalogs", "spell_catalog.json", "Present")
    else:
        report.add(WARN, "4 catalogs", "spell_catalog.json", "Missing tools/data/spell_catalog.json",
                   "Spell resolution will rely on live spellbook / Spell.dbc")

    # 5. LiveState cache / optional TCP probe
    if live_state is not None:
        fresh = bool(live_state.is_transport_fresh()) if hasattr(live_state, "is_transport_fresh") else False
        count = int(live_state.bot_count()) if hasattr(live_state, "bot_count") else 0
        if fresh:
            report.add(OK, "5 livestate_cache", "LiveStateCache", f"Transport fresh ({count} bot(s) cached)")
        else:
            report.add(WARN, "5 livestate_cache", "LiveStateCache", f"Transport not fresh ({count} bot(s) cached)",
                       "Ensure worldserver is running with matching AzerothFriend.LiveState.Secret")
    elif check_live_tcp and live_enable:
        host = str(config.get("AzerothFriend.LiveState.Host", "127.0.0.1")).strip()
        try:
            port = int(config.get("AzerothFriend.LiveState.Port", "8377"))
        except ValueError:
            port = 8377
        try:
            with socket.create_connection((host, port), timeout=1.0):
                report.add(OK, "5 livestate_tcp", f"{host}:{port}", "TCP listener reachable")
        except OSError as err:
            report.add(WARN, "5 livestate_tcp", f"{host}:{port}", f"Listener unreachable: {err}",
                       "Start worldserver with AzerothFriend.LiveState.Enable = 1")

    # 6. Optional DB schema check (only when db_mgr is explicitly supplied)
    if db_mgr is not None:
        try:
            db_mgr.verify_schema()
            db_mgr.verify_context_schema()
            report.add(OK, "6 db_schema", "character_db", "Core and RAM-first context schemas verified")
        except Exception as err:
            report.add(FAIL, "6 db_schema", "character_db", f"Schema verification failed: {err}",
                       "Apply migrations in data/sql/character/")

    return report


def main() -> int:
    parser = argparse.ArgumentParser(description="AzerothFriend Read-Only Preflight Doctor")
    parser.add_argument("--config", type=str, default=None, help="Path to mod-twow-azeroth-friend.conf")
    parser.add_argument("--json", action="store_true", help="Output JSON report")
    parser.add_argument("--tcp", action="store_true", help="Probe LiveState TCP listener")
    args = parser.parse_args()

    config_path = args.config
    if not config_path:
        from azeroth_friend_bridge import resolve_default_config_path
        config_path = resolve_default_config_path()

    report = run_preflight(config_path=config_path, check_live_tcp=args.tcp)
    if args.json:
        print(json.dumps(report.to_dict(), indent=2))
    else:
        print(report.format_text())
    return report.exit_code()


if __name__ == "__main__":
    sys.exit(main())
