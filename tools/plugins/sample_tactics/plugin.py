"""Sample tactics plugin with bounded declarative tactics and custom RPC."""

import logging
from typing import Any, Callable, Dict

from friend_plugins import PluginBase
from friend_tactics import MAX_LIST, MAX_YARDS, TacticsStore

logger = logging.getLogger("azeroth_friend.plugins.sample_tactics")


class Plugin(PluginBase):
    """Provides declarative tactics storage and validation via plugin RPC."""

    def on_load(self, context: Dict[str, Any]) -> None:
        self._bots = context.get("controlled_bots", [])
        shared_store = context.get("tactics_store")
        self._store = shared_store if isinstance(shared_store, TacticsStore) else TacticsStore()
        self.event_counter = 0
        logger.info("Sample tactics plugin loaded (bots=%s)", self._bots)

    def on_event(self, event_type: str, payload: Dict[str, Any], bot_info: Dict[str, Any]) -> None:
        self.event_counter += 1

    def before_shutdown(self) -> None:
        logger.info("Sample tactics plugin shutting down")

    def get_rpc_methods(self) -> Dict[str, Callable[..., Any]]:
        return {
            "tactics.status": self._rpc_tactics_status,
            "tactics.set": self._rpc_tactics_set,
            "tactics.get": self._rpc_tactics_get,
            "tactics.clear": self._rpc_tactics_clear,
        }

    def _rpc_tactics_status(self, **params: Any) -> Dict[str, Any]:
        return {
            "active": True,
            "plugin": self.name,
            "events_seen": self.event_counter,
            "limits": {"max_list": MAX_LIST, "max_yards": MAX_YARDS},
            "rules": self._store.snapshot(),
        }

    def _rpc_tactics_set(self, **params: Any) -> Dict[str, Any]:
        bot_guid = int(params.get("bot_guid") or 0)
        if bot_guid <= 0:
            raise ValueError("bot_guid must be a positive integer")
        raw_tactics = params.get("tactics")
        owner_guid = params.get("owner_guid", params.get("master_guid"))
        control_revision = params.get("control_revision")
        block = self._store.set_tactics(
            bot_guid,
            raw_tactics,
            owner_guid=int(owner_guid) if owner_guid is not None else None,
            control_revision=int(control_revision) if control_revision is not None else None,
        )
        return {
            "ok": True,
            "bot_guid": bot_guid,
            "tactics": block.to_dict(),
            "context": block.format_context(),
        }

    def _rpc_tactics_get(self, **params: Any) -> Dict[str, Any]:
        bot_guid = int(params.get("bot_guid") or 0)
        if bot_guid <= 0:
            raise ValueError("bot_guid must be a positive integer")
        owner_guid = params.get("owner_guid", params.get("master_guid"))
        control_revision = params.get("control_revision")
        block = self._store.get_tactics(
            bot_guid,
            owner_guid=int(owner_guid) if owner_guid is not None else None,
            control_revision=int(control_revision) if control_revision is not None else None,
        )
        return {
            "bot_guid": bot_guid,
            "tactics": block.to_dict(),
            "context": block.format_context(),
        }

    def _rpc_tactics_clear(self, **params: Any) -> Dict[str, Any]:
        bot_guid = int(params.get("bot_guid") or 0)
        if bot_guid <= 0:
            raise ValueError("bot_guid must be a positive integer")
        owner_guid = params.get("owner_guid", params.get("master_guid"))
        control_revision = params.get("control_revision")
        cleared = self._store.clear_tactics(
            bot_guid,
            owner_guid=int(owner_guid) if owner_guid is not None else None,
            control_revision=int(control_revision) if control_revision is not None else None,
        )
        return {"ok": True, "bot_guid": bot_guid, "cleared": cleared}
