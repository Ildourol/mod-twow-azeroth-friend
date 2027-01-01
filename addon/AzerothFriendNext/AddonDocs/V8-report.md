# AzerothFriendNext V8 — Cross-Repository Integration & Reliability Report

## Baseline & Final SHAs
- `development/core` (`main`, untouched): `149f50fc81abeef26d1605bb3caf3183cbb3c938`
- `development/TortoiseBots-extended` (`dev`, untouched — zero blocking bugs found): `ba4420452305f7c3fc9eb33ff5d6f530e9d9964f`
- `development/modules/mod-twow-azeroth-friend` (`dev`): baseline `b3134be59321d8b5a2aa15d1c0244fd6daddfb2a` -> 2 new atomic commits (not pushed; awaiting authorization)

## Server-Side Fixes Applied (Minimal & Verified)
1. `src/AzerothFriendActionDispatcher.cpp:2051` — `CancelOwnerPlan` uses `HasActivePlanStep(botGuid)` so standalone `AttackPack` actions are cancelled during emergency stop.
2. `src/AzerothFriendPartyOrders.cpp:670-685` — `CancelScope::All` now also cancels active `Gather` and `Craft` tasks and clears `NavHops` unconditionally.
3. `src/AzerothFriendCommand.cpp:5304-5317` — `.af aimmo autonomy` emits refreshed `FRIEND_AIMMO` (`BRAIN|`) telemetry so UI panels update immediately.
4. `src/AzerothFriendInspector.cpp:687-692` — removed bare prose `\nUpgrades:` line from `FRIEND_GEAR` payloads so every line is structured `TAG|key=value`.

## Addon Updates (`v1.3.0`, Backwards Compatible)
- `Core/Protocol.lua` — `ParsePipeLine` safely ignores bare non-`|` prose lines (compatible with older servers).
- `Core/Capabilities.lua` — updated `brain.autonomy_lvl` description to reflect V8 telemetry emission.
- `Features/DiagnosticsView.lua` — displays V8 cross-module server contract summary alongside queue and extension status.

## Verification Results
- `Tools/validate_addon.py`: **`PASS`** (`42` Lua, `1` XML, `0` errors)
- `Tests/test_addon_suite.py`: **`31/31 PASS`** (`1.492s`)
- `tools/tests/`: **`22/22 PASS`** (`0.027s`)
- `git diff --check`: **`PASS`** (`EXIT=0`)
- Incremental `G4` Release build (`mangosd.exe` + `realmd.exe`): **`PASS`** (`35s`, `EXIT=0`)
- Deterministic ZIP: `dist/AzerothFriendNext-1.3.0.zip` (`45` files, SHA-256 `b2137d0a964375a3f8bbfbe8904b366203b8080124d290d8740e0b69430d7118`)
- In-game Turtle WoW 1.18.1 (`7272`) runtime test: **`NOT RUN`**

## Deployment Order & Rollback
1. Stage the rebuilt `mangosd.exe` / `realmd.exe` from `vmangos-test-builds/build-repack-staging/bin/Release/` into `server/` (only when authorized).
2. Extract `dist/AzerothFriendNext-1.3.0.zip` into the client's `Interface\AddOns\AzerothFriendNext\`.
3. Rollback: restore previous `server/` binaries and `dist/AzerothFriendNext-1.2.0.zip`.
