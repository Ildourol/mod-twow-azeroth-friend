# AzerothFriendNext — Architecture & Protocol Specification

- **Target client:** Vanilla 1.12.1 / Turtle WoW 1.18.1 (`## Interface: 11200`, strict Lua 5.0).
- **Namespace:** Single global table `AzerothFriendNext` (alias `AFN`).
- **SavedVariables:** `AzerothFriendNextDB` (account), `AzerothFriendNextCharDB` (per-character). Schema version `1` with validation, range clamping, and corrupt-data repair.
- **Zero legacy dependency:** No legacy addon files, assets, or SavedVariables referenced.
- **Zero server edits:** Strictly consumes existing verified `.af` / `AFUI` / `[AF1]` contracts.

## Layers
1. `Core/Bootstrap.lua` — module registry (`Initialize`/`Enable`/`Disable`/`Dispose`).
2. `Core/Compat.lua` — Lua 5.0 helpers, API manifest, markup escaping (`||`), class colors.
3. `Core/Events.lua` & `Core/Scheduler.lua` — pub/sub event bus & idle-safe timer scheduler (stops `OnUpdate` when queue is empty; `<= 5 Hz` cap).
4. `Core/Store.lua` — separates `server`, `observed`, `notes`, and `pendingIntents`.
5. `Core/Protocol.lua` & `Core/Transport.lua` — `[AF1]` hex chunk reassembly (`MAX_PARTS=512`, `MAX_SERIAL_BUFFERS=8`), `FRIEND_AIMMO` pipe parser, `AFUI`/`OAPM` tab parser, throttled outbound `.af` sender (blocks non-`.af` passthrough).
6. `UI/*` — centralized `Theme.lua`, pure-Lua `Widgets.lua`, movable/Escape-safe `WindowManager.lua`, lazy sidebar `Navigation.lua`, `MinimapButton.lua`, compact `HUD.lua`.
7. `Features/*` — 13 integrated tabs covering A–W.

## Verified Server Contract (`src/` read-only audit, commit `ae2f3fb`)
- **Inbound addon prefixes:** `AFUI\t` and `OAPM\t` (`HELLO`, `LIST`, `PAGE`, `DIAG`, `GEAR`, `BAGS`, `CRAFT`, `CHOICES`, `WATCH`, `UNWATCH`, `GOTO`, `CMD`).
- **Outbound `[AF1]` envelope:** `[AF1] <serial>:<part>:<total>:<hex>` -> `[AFBOT <guid> <name>] [<TAG>] <body>`.
- **Handled `FRIEND_AIMMO` tags:** `BRAIN`, `PERS`, `NEEDS`, `AMB`, `REL`, `LEARN`, `DRIVES`, `BUDGET`, `CFG`, `FLAGS`, `DIARY`, `LOG`, `GATES`, `RECEIPT`.
- **Known backend gaps (`addon-backend-gaps.md`):**
  1. No per-request correlation IDs on `.af` / `AFUI` commands (`sent_unconfirmed` UX used).
  2. `.af aimmo autonomy` returns chat SysMsg only (no structured `BRAIN|` re-emit).
  3. `.af aimmo tool` is `[VALIDATION_ONLY]` on server (no in-game dispatch).
  4. No paginated NPC/item/quest world-catalog search endpoint.
  5. Offline owner progression requires core session lifecycle support.
  6. `AllowRawPassthrough = 0` on server.
