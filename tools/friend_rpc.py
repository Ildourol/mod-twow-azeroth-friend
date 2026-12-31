"""JSON-RPC 2.0 Gateway Server for AzerothFriend Python Bridge.

Exposes a lightweight, loopback HTTP JSON-RPC 2.0 endpoint (127.0.0.1:8378)
for administrative inspection, CLI tools (af_ctl.py), health diagnostics,
and runtime companion control.
Adapted from agent-wow architectural innovations (MAF-060).
"""

import hashlib
import hmac
import http.server
import json
import logging
import socketserver
import threading
import time
from typing import Any, Callable, Dict, List, Optional, Set, Tuple

from friend_preflight import is_loopback_host

logger = logging.getLogger("azeroth_friend.rpc")

CODE_PARSE = -32700
CODE_INVALID_REQUEST = -32600
CODE_METHOD_NOT_FOUND = -32601
CODE_INVALID_PARAMS = -32602
CODE_INTERNAL = -32000
CODE_NOT_IN_WORLD = -32001
CODE_DISCONNECTED = -32002
CODE_GAME_REFUSAL = -32003
CODE_TIMEOUT = -32004

# Strict parameter schemas for built-in methods: method -> (allowed_keys, required_keys)
_BUILTIN_PARAM_SCHEMAS: Dict[str, Tuple[Set[str], Set[str]]] = {
    "session.status": (set(), set()),
    "session.health": (set(), set()),
    "session.shutdown": (set(), set()),
    "session.preflight": (set(), set()),
    "companion.list": (set(), set()),
    "companion.status": ({"bot_guid"}, {"bot_guid"}),
    "companion.action_invoke": ({"bot_guid", "action", "params"}, {"bot_guid", "action"}),
    "companion.goal_set": ({"bot_guid", "goal", "goal_type"}, {"bot_guid", "goal"}),
    "companion.mode_set": ({"bot_guid", "mode"}, {"bot_guid", "mode"}),
    "companion.autonomy_set": ({"bot_guid", "enabled"}, {"bot_guid", "enabled"}),
    "companion.vitals": ({"bot_guid"}, {"bot_guid"}),
    "companion.units": ({"bot_guid", "hostile", "limit"}, {"bot_guid"}),
    "companion.plan_status": ({"bot_guid"}, {"bot_guid"}),
    "companion.trade_status": ({"bot_guid"}, {"bot_guid"}),
    "companion.events": ({"since", "kinds", "bot_guid", "limit"}, set()),
    "world.search_zone": ({"query", "limit"}, {"query"}),
    "world.catalog_stats": (set(), set()),
}


class JSONRPCError(Exception):
    def __init__(self, code: int, message: str, data: Any = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.data = data

    def to_dict(self) -> Dict[str, Any]:
        res: Dict[str, Any] = {"code": self.code, "message": self.message}
        if self.data is not None:
            res["data"] = self.data
        return res


class JSONRPCServer:
    """Threaded loopback JSON-RPC 2.0 server."""

    def __init__(self, host: str = "127.0.0.1", port: int = 8378, bridge: Any = None,
                 action_queue_enabled: bool = False, auth_token: str = ""):
        self.host = host
        self.port = port
        self.bridge = bridge
        self.action_queue_enabled = bool(action_queue_enabled)
        self.auth_token = str(auth_token or "").strip()
        self.methods: Dict[str, Callable[..., Any]] = {}
        self._server: Optional[socketserver.ThreadingTCPServer] = None
        self._thread: Optional[threading.Thread] = None
        self._running = False
        self._start_time = time.monotonic()
        self._register_default_methods()

    def register_method(self, name: str, func: Callable[..., Any]) -> None:
        self.methods[name] = func

    def _register_default_methods(self) -> None:
        self.register_method("session.status", self._rpc_session_status)
        self.register_method("session.health", self._rpc_session_health)
        self.register_method("session.shutdown", self._rpc_session_shutdown)
        self.register_method("session.preflight", self._rpc_session_preflight)
        self.register_method("companion.list", self._rpc_companion_list)
        self.register_method("companion.status", self._rpc_companion_status)
        self.register_method("companion.action_invoke", self._rpc_companion_action_invoke)
        self.register_method("companion.goal_set", self._rpc_companion_goal_set)
        self.register_method("companion.mode_set", self._rpc_companion_mode_set)
        self.register_method("companion.autonomy_set", self._rpc_companion_autonomy_set)
        self.register_method("companion.vitals", self._rpc_companion_vitals)
        self.register_method("companion.units", self._rpc_companion_units)
        self.register_method("companion.plan_status", self._rpc_companion_plan_status)
        self.register_method("companion.trade_status", self._rpc_companion_trade_status)
        self.register_method("companion.events", self._rpc_companion_events)
        self.register_method("world.search_zone", self._rpc_world_search_zone)
        self.register_method("world.catalog_stats", self._rpc_world_catalog_stats)

    def _effective_auth_token(self) -> str:
        return str(getattr(self.bridge, "rpc_auth_token", self.auth_token) or "").strip()

    def check_http_request(self, headers: Any) -> Tuple[int, str]:
        """Validate loopback Host, absence of browser Origin/Sec-Fetch-Site, and optional Bearer token."""
        if headers.get("Origin") is not None or headers.get("Sec-Fetch-Site") is not None:
            return 403, "local process requests only"
        host_hdr = str(headers.get("Host") or "").strip()
        if host_hdr:
            if host_hdr.startswith("[") and "]" in host_hdr:
                host_only = host_hdr[1:host_hdr.index("]")]
            elif ":" in host_hdr:
                host_only = host_hdr.rsplit(":", 1)[0]
            else:
                host_only = host_hdr
            if not is_loopback_host(host_only):
                return 403, "local process requests only"

        expected = self._effective_auth_token()
        if expected:
            auth_hdr = str(headers.get("Authorization") or "")
            if not auth_hdr.startswith("Bearer "):
                return 401, "unauthorized"
            provided = auth_hdr[7:].strip()
            exp_hash = hashlib.sha256(expected.encode("utf-8")).digest()
            got_hash = hashlib.sha256(provided.encode("utf-8")).digest()
            if not hmac.compare_digest(got_hash, exp_hash):
                return 401, "unauthorized"
        return 200, ""

    def dispatch(self, request_bytes: bytes) -> bytes:
        try:
            req = json.loads(request_bytes.decode("utf-8"))
        except Exception as e:
            return json.dumps({
                "jsonrpc": "2.0",
                "error": {"code": CODE_PARSE, "message": f"Parse error: {e}"},
                "id": None
            }).encode("utf-8")

        if not isinstance(req, dict):
            return json.dumps({
                "jsonrpc": "2.0",
                "error": {"code": CODE_INVALID_REQUEST, "message": "Invalid Request"},
                "id": None
            }).encode("utf-8")

        req_id = req.get("id")
        if isinstance(req_id, bool) or not isinstance(req_id, (type(None), str, int, float)):
            return json.dumps({
                "jsonrpc": "2.0",
                "error": {"code": CODE_INVALID_REQUEST, "message": "Invalid Request: invalid id"},
                "id": None
            }).encode("utf-8")
        if req.get("jsonrpc") != "2.0":
            return json.dumps({
                "jsonrpc": "2.0",
                "error": {"code": CODE_INVALID_REQUEST, "message": "Invalid Request: jsonrpc must be '2.0'"},
                "id": req_id
            }).encode("utf-8")

        method_name = req.get("method")
        params = req.get("params")

        if not method_name or not isinstance(method_name, str):
            return json.dumps({
                "jsonrpc": "2.0",
                "error": {"code": CODE_INVALID_REQUEST, "message": "Invalid method name"},
                "id": req_id
            }).encode("utf-8")

        handler = self.methods.get(method_name)
        if not handler:
            return json.dumps({
                "jsonrpc": "2.0",
                "error": {"code": CODE_METHOD_NOT_FOUND, "message": f"Method not found: {method_name}"},
                "id": req_id
            }).encode("utf-8")

        schema = _BUILTIN_PARAM_SCHEMAS.get(method_name)
        if schema is not None:
            allowed_keys, required_keys = schema
            if params is None:
                if required_keys:
                    return json.dumps({
                        "jsonrpc": "2.0",
                        "error": {"code": CODE_INVALID_PARAMS, "message": f"Missing required params: {sorted(required_keys)}"},
                        "id": req_id
                    }).encode("utf-8")
            elif isinstance(params, dict):
                unknown = sorted(set(params) - allowed_keys)
                if unknown:
                    return json.dumps({
                        "jsonrpc": "2.0",
                        "error": {"code": CODE_INVALID_PARAMS, "message": f"Invalid params: unknown field(s) {unknown}"},
                        "id": req_id
                    }).encode("utf-8")
                missing = sorted(required_keys - set(params))
                if missing:
                    return json.dumps({
                        "jsonrpc": "2.0",
                        "error": {"code": CODE_INVALID_PARAMS, "message": f"Invalid params: missing required field(s) {missing}"},
                        "id": req_id
                    }).encode("utf-8")
            else:
                return json.dumps({
                    "jsonrpc": "2.0",
                    "error": {"code": CODE_INVALID_PARAMS, "message": "Invalid params: expected JSON object"},
                    "id": req_id
                }).encode("utf-8")

        try:
            if params is None:
                result = handler()
            elif isinstance(params, list):
                result = handler(*params)
            elif isinstance(params, dict):
                result = handler(**params)
            else:
                result = handler(params)

            return json.dumps({
                "jsonrpc": "2.0",
                "result": result,
                "id": req_id
            }, ensure_ascii=False).encode("utf-8")
        except JSONRPCError as err:
            return json.dumps({
                "jsonrpc": "2.0",
                "error": err.to_dict(),
                "id": req_id
            }).encode("utf-8")
        except TypeError as err:
            return json.dumps({
                "jsonrpc": "2.0",
                "error": {"code": CODE_INVALID_PARAMS, "message": f"Invalid params: {err}"},
                "id": req_id
            }).encode("utf-8")
        except Exception as err:
            logger.exception("Error executing RPC method %s", method_name)
            return json.dumps({
                "jsonrpc": "2.0",
                "error": {"code": CODE_INTERNAL, "message": str(err)},
                "id": req_id
            }).encode("utf-8")

    # --- Default RPC Handlers ---

    def _rpc_session_status(self) -> Dict[str, Any]:
        uptime_sec = round(time.monotonic() - self._start_time, 1)
        bots_count = 0
        livestate_connected = False
        if self.bridge:
            if hasattr(self.bridge, "state_store"):
                store = self.bridge.state_store
                if hasattr(store, "bot_count"):
                    bots_count = int(store.bot_count())
                else:
                    bots_count = len(getattr(store, "_bots", {}))
            if hasattr(self.bridge, "livestate_client"):
                client = getattr(self.bridge, "livestate_client")
                livestate_connected = bool(client and getattr(client, "connected", False))
        return {
            "uptime_seconds": uptime_sec,
            "managed_bots": bots_count,
            "livestate_connected": livestate_connected,
            "planner_mode": getattr(self.bridge, "planner_mode", "python_only") if self.bridge else "python_only",
            "action_queue_enabled": bool(getattr(self.bridge, "action_queue_enabled", self.action_queue_enabled)) if self.bridge else self.action_queue_enabled,
            "rpc_methods": sorted(list(self.methods.keys()))
        }

    def _rpc_session_health(self) -> Dict[str, Any]:
        health: Dict[str, Any] = {"status": "ok", "checks": {}}
        if self.bridge and hasattr(self.bridge, "db_mgr"):
            try:
                db = self.bridge.db_mgr
                with db.get_connection():
                    health["checks"]["mysql"] = "connected"
            except Exception as e:
                health["checks"]["mysql"] = f"error: {e}"
                health["status"] = "degraded"
        return health

    def _rpc_session_shutdown(self) -> Dict[str, str]:
        def do_stop():
            time.sleep(0.5)
            if self.bridge and hasattr(self.bridge, "stop"):
                self.bridge.stop()

        threading.Thread(target=do_stop, daemon=True).start()
        return {"status": "shutting_down"}

    def _rpc_companion_list(self) -> List[Dict[str, Any]]:
        if not self.bridge or not hasattr(self.bridge, "db_mgr"):
            return []
        try:
            bots = self.bridge.db_mgr.fetch_all_controlled_bots()
            return bots or []
        except Exception as e:
            raise JSONRPCError(-32000, f"Database query failed: {e}")

    def _rpc_companion_status(self, bot_guid: int) -> Dict[str, Any]:
        if not self.bridge or not hasattr(self.bridge, "db_mgr"):
            raise JSONRPCError(-32000, "Bridge not attached")
        try:
            bot = self.bridge.db_mgr.fetch_bot_info(int(bot_guid))
            if not bot:
                raise JSONRPCError(-32004, f"Bot GUID {bot_guid} not found")
            return bot
        except JSONRPCError:
            raise
        except Exception as e:
            raise JSONRPCError(-32000, f"Query failed: {e}")

    def _is_action_queue_enabled(self) -> bool:
        return bool(getattr(self.bridge, "action_queue_enabled", self.action_queue_enabled))

    def _rpc_companion_action_invoke(self, bot_guid: int, action: str, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        if not self.bridge or not hasattr(self.bridge, "db_mgr"):
            raise JSONRPCError(-32000, "Bridge not attached")
        params = params or {}
        aq_enabled = self._is_action_queue_enabled()
        try:
            bot = self.bridge.db_mgr.fetch_bot_info(int(bot_guid))
            if aq_enabled and (not bot or not bot.get("enabled") or not bot.get("bridge_enabled")):
                raise JSONRPCError(-32004, f"Bot GUID {bot_guid} not found or disabled")
            rev = int(bot["control_revision"]) if (bot and bot.get("control_revision") is not None) else (0 if aq_enabled else 1)
            master_guid = int((bot or {}).get("master_guid") or 0)
            step = {"action": action, "params": params}
            if aq_enabled:
                from friend_action_catalog import normalize_plan
                validated, rejects = normalize_plan(
                    [step],
                    max_steps=1,
                    authority="owner_command",
                    allow_raw_passthrough=False,
                    action_queue_enabled=True,
                )
                if rejects or not validated:
                    raise JSONRPCError(-32602, f"Rejected action '{action}': {'; '.join(rejects) or 'invalid'}")
                if master_guid <= 0:
                    raise JSONRPCError(-32000, f"Bot GUID {bot_guid} has no owner master_guid")
                step = validated[0]

            plan_id = "rpc_" + str(int(time.time()))[-6:]
            inserted = self.bridge.db_mgr.insert_action_plan(
                int(bot_guid), plan_id, [step],
                thought=f"Manual RPC action '{action}' submitted by operator.",
                authority="owner_command",
                revision=rev,
                origin_source_guid=master_guid or None,
                action_queue_enabled=aq_enabled,
            )
            if aq_enabled and not inserted:
                raise JSONRPCError(-32000, "Action rejected due to stale revision, claim, or ownership mismatch")
            return {"status": "dispatched", "plan_id": plan_id, "step": step}
        except JSONRPCError:
            raise
        except Exception as e:
            raise JSONRPCError(-32000, f"Failed to invoke action: {e}")

    def _rpc_companion_goal_set(self, bot_guid: int, goal: str, goal_type: str = "short") -> Dict[str, Any]:
        if not self.bridge or not hasattr(self.bridge, "db_mgr"):
            raise JSONRPCError(-32000, "Bridge not attached")
        try:
            bot = self.bridge.db_mgr.fetch_bot_info(int(bot_guid))
            if not bot:
                raise JSONRPCError(-32004, f"Bot GUID {bot_guid} not found")
            rev = int(bot["control_revision"]) if bot.get("control_revision") is not None else 0
            ok = self.bridge.db_mgr.replace_short_term_goal(int(bot_guid), rev, goal)
            if not ok:
                raise JSONRPCError(-32000, "Goal update rejected due to stale revision or disabled bridge")
            return {"status": "updated", "bot_guid": bot_guid, "goal": goal}
        except JSONRPCError:
            raise
        except Exception as e:
            raise JSONRPCError(-32000, f"Failed to set goal: {e}")

    def _rpc_companion_mode_set(self, bot_guid: int, mode: str) -> Dict[str, Any]:
        mode = mode.lower().strip()
        if mode not in ("combat", "travel", "idle", "social"):
            raise JSONRPCError(-32602, f"Invalid mode '{mode}'. Choose from: combat, travel, idle, social")
        return self._rpc_companion_action_invoke(bot_guid, "set_action_mode", {"mode": mode})

    def _rpc_companion_autonomy_set(self, bot_guid: int, enabled: bool) -> Dict[str, Any]:
        val = "on" if enabled else "off"
        return self._rpc_companion_action_invoke(bot_guid, "set_autonomy", {"value": val})

    def _require_live_snapshot(self, bot_guid: int) -> Dict[str, Any]:
        store = getattr(self.bridge, "state_store", None) if self.bridge else None
        if store is None:
            raise JSONRPCError(CODE_DISCONNECTED, "Live-state cache not attached")
        try:
            guid = int(bot_guid)
        except (TypeError, ValueError):
            raise JSONRPCError(CODE_INVALID_PARAMS, "bot_guid must be an integer")
        if guid <= 0:
            raise JSONRPCError(CODE_INVALID_PARAMS, "bot_guid must be positive")
        snap = store.snapshot(guid)
        if snap is None:
            raise JSONRPCError(CODE_NOT_IN_WORLD, f"Bot GUID {guid} has no live-state snapshot")
        return snap

    def _rpc_session_preflight(self) -> Dict[str, Any]:
        from friend_preflight import run_preflight
        report = run_preflight(
            config=getattr(self.bridge, "config", None) if self.bridge else None,
            db_mgr=getattr(self.bridge, "db_mgr", None) if self.bridge else None,
            live_state=getattr(self.bridge, "state_store", None) if self.bridge else None,
        )
        return report.to_dict()

    def _rpc_companion_vitals(self, bot_guid: int) -> Dict[str, Any]:
        snap = self._require_live_snapshot(bot_guid)
        return {
            "bot_guid": int(bot_guid),
            "live_state_ts": snap.get("live_state_ts"),
            "live_state_age": snap.get("live_state_age"),
            "control_revision": snap.get("control_revision"),
            "health_pct": snap.get("health_pct"),
            "power_pct": snap.get("power_pct"),
            "in_combat": bool(snap.get("in_combat")),
            "level": snap.get("level"),
            "map_id": snap.get("map_id"),
            "pos_x": snap.get("pos_x"),
            "pos_y": snap.get("pos_y"),
            "pos_z": snap.get("pos_z"),
            "orientation": snap.get("orientation"),
            "owner": snap.get("owner") or {},
        }

    def _rpc_companion_units(self, bot_guid: int, hostile: Optional[bool] = None, limit: int = 50) -> Dict[str, Any]:
        snap = self._require_live_snapshot(bot_guid)
        env = snap.get("environment") or {}
        nearby = env.get("nearby") if isinstance(env, dict) else []
        if not isinstance(nearby, list):
            nearby = []
        cap = max(1, min(200, int(limit or 50)))
        units: List[Dict[str, Any]] = []
        for ent in nearby:
            if not isinstance(ent, dict):
                continue
            if hostile is not None:
                is_hostile = str(ent.get("type") or "").lower() in ("hostile", "threat", "enemy_player") or bool(ent.get("hostile"))
                if bool(hostile) != is_hostile:
                    continue
            units.append(ent)
            if len(units) >= cap:
                break
        return {"bot_guid": int(bot_guid), "units": units, "total": len(units)}

    def _rpc_companion_plan_status(self, bot_guid: int) -> Dict[str, Any]:
        snap = self._require_live_snapshot(bot_guid)
        guid = int(bot_guid)
        store = getattr(self.bridge, "state_store", None)
        mem = getattr(self.bridge, "memory", None)
        active_plan = mem.get_active_plan(guid) if mem and hasattr(mem, "get_active_plan") else []
        diag = store.diagnostics(guid) if store and hasattr(store, "diagnostics") else {}
        return {
            "bot_guid": guid,
            "control_revision": snap.get("control_revision"),
            "goal_status": snap.get("goal_status"),
            "current_goal": snap.get("current_goal"),
            "autonomy_enabled": snap.get("autonomy_enabled"),
            "active_plan": active_plan,
            "diagnostics": diag,
        }

    def _rpc_companion_trade_status(self, bot_guid: int) -> Dict[str, Any]:
        snap = self._require_live_snapshot(bot_guid)
        trade = snap.get("trade")
        if not isinstance(trade, dict):
            vitals = snap.get("vitals")
            trade = vitals.get("trade") if isinstance(vitals, dict) else {}
        return {"bot_guid": int(bot_guid), "trade": trade if isinstance(trade, dict) else {}}

    def _rpc_companion_events(
        self,
        since: int = 0,
        kinds: Optional[List[str]] = None,
        bot_guid: Optional[int] = None,
        limit: int = 100,
    ) -> Dict[str, Any]:
        event_log = getattr(self.bridge, "event_log", None) if self.bridge else None
        if event_log is None:
            return {"events": [], "next": 0, "oldest": 1, "dropped": False, "more": False}
        return event_log.read(since=since, kinds=kinds, bot_guid=bot_guid, limit=limit)

    def _rpc_world_search_zone(self, query: str, limit: int = 10) -> List[Dict[str, Any]]:
        try:
            from friend_catalogs import WorldCatalog
            cat = WorldCatalog.get_instance()
            return cat.search_zones(query, limit=int(limit))
        except Exception as e:
            raise JSONRPCError(-32000, f"Catalog search failed: {e}")

    def _rpc_world_catalog_stats(self) -> Dict[str, Any]:
        try:
            from friend_catalogs import WorldCatalog
            cat = WorldCatalog.get_instance()
            return cat.get_stats()
        except Exception as e:
            raise JSONRPCError(-32000, f"Stats failed: {e}")

    # --- V3 Additive HTTP Helpers ---

    def handle_v3_status(self) -> Dict[str, Any]:
        base = self._rpc_session_status()
        try:
            import friend_decide_router  # type: ignore
            router_available = callable(getattr(friend_decide_router, "handle_v3_decide", None))
        except ImportError:
            router_available = False
        return {
            "ok": True,
            "api_version": "v3",
            "v3_decide_available": router_available,
            "uptime_seconds": base.get("uptime_seconds", 0.0),
            "managed_bots": base.get("managed_bots", 0),
            "livestate_connected": bool(base.get("livestate_connected", False)),
            "planner_mode": base.get("planner_mode", "python_only"),
            "action_queue_enabled": bool(base.get("action_queue_enabled", False)),
            "auth_required": bool(self._effective_auth_token()),
        }

    def handle_v3_decide(self, payload: Dict[str, Any]) -> Tuple[int, Dict[str, Any]]:
        try:
            import friend_decide_router  # type: ignore
        except ImportError:
            return 503, {"error": "v3_decide_unavailable", "message": "friend_decide_router module is not available"}
        handler = getattr(friend_decide_router, "handle_v3_decide", None)
        if not callable(handler):
            return 503, {"error": "v3_decide_unavailable", "message": "friend_decide_router.handle_v3_decide is not available"}
        try:
            bridge = self.bridge
            result = handler(
                payload,
                budget_ledger=getattr(bridge, "budget_ledger", None) if bridge is not None else None,
                provider_router=getattr(bridge, "provider_router", None) if bridge is not None else None,
                llm_fn=getattr(bridge, "llm_fn", None) if bridge is not None else None,
                chat_gate=getattr(bridge, "chat_gate", None) if bridge is not None else None,
                market_tracker=getattr(bridge, "market_tracker", None) if bridge is not None else None,
                rollup=getattr(bridge, "rollup", None) if bridge is not None else None,
            )
            if isinstance(result, tuple) and len(result) == 2 and isinstance(result[0], int) and isinstance(result[1], dict):
                return result[0], result[1]
            if isinstance(result, dict):
                return 200, result
            return 200, {"result": result}
        except Exception as e:
            logger.exception("Error handling /v3/decide")
            return 500, {"error": "v3_decide_error", "message": str(e)}

    # --- Server Lifecycle ---

    def start(self) -> None:
        if self._running:
            return

        rpc_server_inst = self

        class _Handler(http.server.BaseHTTPRequestHandler):
            def _send_json(self, status_code: int, payload: Any) -> None:
                raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
                self.send_response(status_code)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("X-Content-Type-Options", "nosniff")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

            def _authorize(self) -> bool:
                auth_status, auth_msg = rpc_server_inst.check_http_request(self.headers)
                if auth_status != 200:
                    self.send_response(auth_status)
                    if auth_status == 401:
                        self.send_header("WWW-Authenticate", "Bearer")
                    self.end_headers()
                    self.wfile.write(auth_msg.encode("utf-8"))
                    return False
                return True

            def do_GET(self):
                if self.path != "/v3/status":
                    self.send_response(404)
                    self.end_headers()
                    return
                if not self._authorize():
                    return
                self._send_json(200, rpc_server_inst.handle_v3_status())

            def do_POST(self):
                if self.path not in ("/rpc", "/v3/decide", "/v3/status"):
                    self.send_response(404)
                    self.end_headers()
                    return
                if not self._authorize():
                    return
                if self.path == "/v3/status":
                    self._send_json(200, rpc_server_inst.handle_v3_status())
                    return
                try:
                    content_len = int(self.headers.get("Content-Length", 0))
                except (TypeError, ValueError):
                    self.send_response(400)
                    self.end_headers()
                    return
                if content_len < 0 or content_len > 1024 * 1024:
                    self.send_response(413 if content_len > 1024 * 1024 else 400)
                    self.end_headers()
                    return
                body = self.rfile.read(content_len)
                if self.path == "/v3/decide":
                    try:
                        payload = json.loads(body.decode("utf-8")) if body else {}
                    except Exception as e:
                        self._send_json(400, {"error": "invalid_json", "message": str(e)})
                        return
                    if not isinstance(payload, dict):
                        self._send_json(400, {"error": "invalid_payload", "message": "expected JSON object"})
                        return
                    status_code, resp_payload = rpc_server_inst.handle_v3_decide(payload)
                    self._send_json(status_code, resp_payload)
                    return
                response = rpc_server_inst.dispatch(body)
                self.send_response(200)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("X-Content-Type-Options", "nosniff")
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)

            def log_message(self, format, *args):
                # Suppress normal HTTP access logs from polluting console
                pass

        if not is_loopback_host(self.host):
            logger.error("Refusing to bind JSON-RPC gateway on non-loopback host '%s'", self.host)
            self._running = False
            return

        try:
            socketserver.ThreadingTCPServer.allow_reuse_address = True
            self._server = socketserver.ThreadingTCPServer((self.host, self.port), _Handler)
            self._server.daemon_threads = True
            self._running = True
            self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)
            self._thread.start()
            logger.info("JSON-RPC 2.0 gateway listening on http://%s:%d/rpc", self.host, self.port)
        except Exception as e:
            logger.warning("Could not bind JSON-RPC gateway on %s:%d: %s", self.host, self.port, e)
            self._running = False

    def stop(self) -> None:
        if not self._running:
            return
        self._running = False
        if self._server:
            try:
                self._server.shutdown()
                self._server.server_close()
            except Exception:
                pass
        if self._thread:
            self._thread.join(timeout=1.0)
        logger.info("JSON-RPC 2.0 gateway stopped")
