#!/usr/bin/env python3
"""af_ctl.py - AzerothFriend Bridge CLI Remote Controller.

Communicates with the running mod-azeroth-friend Python bridge via loopback
JSON-RPC 2.0 (http://127.0.0.1:8378/rpc).
Adapted from agent-wow architectural innovations (MAF-060).

Usage:
    python tools/af_ctl.py [--url <rpc_url>] status
    python tools/af_ctl.py health
    python tools/af_ctl.py v3-status
    python tools/af_ctl.py v3-decide [payload_json]
    python tools/af_ctl.py list
    python tools/af_ctl.py bot <guid>
    python tools/af_ctl.py vitals <guid>
    python tools/af_ctl.py units <guid>
    python tools/af_ctl.py plan <guid>
    python tools/af_ctl.py trade <guid>
    python tools/af_ctl.py events [since]
    python tools/af_ctl.py preflight
    python tools/af_ctl.py mode <guid> <combat|travel|idle|social>
    python tools/af_ctl.py goal <guid> "New goal text"
    python tools/af_ctl.py autonomy <guid> <on|off>
    python tools/af_ctl.py invoke <guid> <action> [params_json]
    python tools/af_ctl.py zone <query>
    python tools/af_ctl.py stats
"""

import json
import os
import sys
import urllib.error
import urllib.request
from typing import Any, Dict, Optional

DEFAULT_URL = "http://127.0.0.1:8378/rpc"


def rpc_call(method: str, params: Any = None, url: str = DEFAULT_URL, token: Optional[str] = None) -> Dict[str, Any]:
    payload = {
        "jsonrpc": "2.0",
        "method": method,
        "params": params,
        "id": 1
    }
    data = json.dumps(payload).encode("utf-8")
    headers = {"Content-Type": "application/json"}
    bearer = token if token is not None else os.environ.get("AZEROTH_FRIEND_RPC_TOKEN", "")
    if bearer:
        headers["Authorization"] = f"Bearer {bearer.strip()}"
    req = urllib.request.Request(
        url,
        data=data,
        headers=headers,
    )
    try:
        with urllib.request.urlopen(req, timeout=5.0) as resp:
            body = resp.read().decode("utf-8")
            return json.loads(body)
    except urllib.error.URLError as e:
        print(f"Error: Could not connect to bridge RPC at {url}: {e}", file=sys.stderr)
        print("Ensure the AzerothFriend bridge is running with RPC enabled.", file=sys.stderr)
        sys.exit(1)


def _base_url(rpc_url: str) -> str:
    stripped = rpc_url.rstrip("/")
    if stripped.endswith("/rpc"):
        return stripped[:-4]
    return stripped


def _http_json(
    url: str,
    payload: Optional[Dict[str, Any]] = None,
    method: str = "GET",
    token: Optional[str] = None,
) -> Dict[str, Any]:
    headers: Dict[str, str] = {}
    data: Optional[bytes] = None
    if payload is not None:
        data = json.dumps(payload).encode("utf-8")
        headers["Content-Type"] = "application/json"
    bearer = token if token is not None else os.environ.get("AZEROTH_FRIEND_RPC_TOKEN", "")
    if bearer:
        headers["Authorization"] = f"Bearer {bearer.strip()}"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=5.0) as resp:
            body = resp.read().decode("utf-8")
            return json.loads(body)
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", errors="replace")
        print(f"Error: HTTP {e.code} from {url}: {body}", file=sys.stderr)
        sys.exit(1)
    except urllib.error.URLError as e:
        print(f"Error: Could not connect to bridge at {url}: {e}", file=sys.stderr)
        print("Ensure the AzerothFriend bridge is running with RPC enabled.", file=sys.stderr)
        sys.exit(1)


def main():
    args = list(sys.argv[1:])
    url = DEFAULT_URL
    if args and args[0] == "--url":
        if len(args) < 2:
            print("Usage: af_ctl.py [--url <rpc_url>] <command> [args...]", file=sys.stderr)
            sys.exit(1)
        url = args[1]
        args = args[2:]
    elif args and args[0].startswith("--url="):
        url = args[0].split("=", 1)[1]
        args = args[1:]

    if not args:
        print(__doc__)
        sys.exit(0)

    cmd = args[0].lower().strip()

    if cmd == "status":
        res = rpc_call("session.status", url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "health":
        res = rpc_call("session.health", url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "v3-status":
        res = _http_json(f"{_base_url(url)}/v3/status", method="GET")
        print(json.dumps(res, indent=2))

    elif cmd == "v3-decide":
        payload: Dict[str, Any] = {}
        if len(args) >= 2:
            try:
                parsed = json.loads(args[1])
            except Exception as e:
                print(f"Error parsing payload JSON: {e}", file=sys.stderr)
                sys.exit(1)
            if not isinstance(parsed, dict):
                print("Error: v3-decide payload must be a JSON object.", file=sys.stderr)
                sys.exit(1)
            payload = parsed
        res = _http_json(f"{_base_url(url)}/v3/decide", payload=payload, method="POST")
        print(json.dumps(res, indent=2))

    elif cmd == "list":
        res = rpc_call("companion.list", url=url)
        bots = res.get("result", [])
        if not bots:
            print("No managed bots currently registered.")
        else:
            print(f"Managed Companion Bots ({len(bots)}):")
            for b in bots:
                guid = b.get("guid") or b.get("bot_guid")
                name = b.get("name") or b.get("bot_name")
                goal = b.get("current_goal") or b.get("goal") or "None"
                mode = b.get("action_mode") or "idle"
                print(f"  - [{guid}] {name} (Mode: {mode}, Goal: '{goal}')")

    elif cmd == "bot":
        if len(args) < 2:
            print("Usage: af_ctl.py bot <guid>")
            sys.exit(1)
        guid = int(args[1])
        res = rpc_call("companion.status", {"bot_guid": guid}, url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd in ("vitals", "units", "plan", "trade"):
        if len(args) < 2:
            print(f"Usage: af_ctl.py {cmd} <guid>")
            sys.exit(1)
        guid = int(args[1])
        method_map = {
            "vitals": "companion.vitals",
            "units": "companion.units",
            "plan": "companion.plan_status",
            "trade": "companion.trade_status",
        }
        res = rpc_call(method_map[cmd], {"bot_guid": guid}, url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "events":
        since = int(args[1]) if len(args) >= 2 else 0
        res = rpc_call("companion.events", {"since": since}, url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "preflight":
        res = rpc_call("session.preflight", url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "mode":
        if len(args) < 3:
            print("Usage: af_ctl.py mode <guid> <combat|travel|idle|social>")
            sys.exit(1)
        guid = int(args[1])
        mode = args[2]
        res = rpc_call("companion.mode_set", {"bot_guid": guid, "mode": mode}, url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "goal":
        if len(args) < 3:
            print("Usage: af_ctl.py goal <guid> <goal_text>")
            sys.exit(1)
        guid = int(args[1])
        goal = args[2]
        res = rpc_call("companion.goal_set", {"bot_guid": guid, "goal": goal}, url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "autonomy":
        if len(args) < 3:
            print("Usage: af_ctl.py autonomy <guid> <on|off>")
            sys.exit(1)
        guid = int(args[1])
        enabled = args[2].lower() in ("1", "true", "on", "yes")
        res = rpc_call("companion.autonomy_set", {"bot_guid": guid, "enabled": enabled}, url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "invoke":
        if len(args) < 3:
            print("Usage: af_ctl.py invoke <guid> <action> [params_json]")
            sys.exit(1)
        guid = int(args[1])
        action = args[2]
        params = {}
        if len(args) >= 4:
            try:
                params = json.loads(args[3])
            except Exception as e:
                print(f"Error parsing params JSON: {e}", file=sys.stderr)
                sys.exit(1)
        res = rpc_call("companion.action_invoke", {"bot_guid": guid, "action": action, "params": params}, url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "zone":
        if len(args) < 2:
            print("Usage: af_ctl.py zone <query>")
            sys.exit(1)
        query = args[1]
        res = rpc_call("world.search_zone", {"query": query}, url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "stats":
        res = rpc_call("world.catalog_stats", url=url)
        print(json.dumps(res.get("result", res), indent=2))

    elif cmd == "shutdown":
        res = rpc_call("session.shutdown", url=url)
        print(json.dumps(res.get("result", res), indent=2))

    else:
        print(f"Unknown command '{cmd}'. Run af_ctl.py without arguments for usage.")
        sys.exit(1)


if __name__ == "__main__":
    main()
