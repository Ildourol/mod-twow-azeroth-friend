# V10 Deep Audit, Optimization & Cross-Module Integration Report

## Repository SHAs
- `development/core` (`main`, read-only untouched): `149f50fc81abeef26d1605bb3caf3183cbb3c938`
- `development/TortoiseBots-extended` (`dev`): V9 `53fff6a64` -> V10 commit (2 commits ahead of `origin/dev`; NOT pushed)
- `development/modules/mod-twow-azeroth-friend` (`dev`): V8 `f0ad9b5` -> V10 commit (1 commit ahead of `origin/dev`; NOT pushed)

## V10 Fixes Applied

### `TortoiseBots-extended` (`dev`)
1. **HIGH — `BattleGroundTactics.cpp` (`TB-04`):** Counted `nearbyAllies` using `"nearest friendly players"` instead of the dead branch inside unfriendly-only `"possible targets"`.
2. **MEDIUM — `MovementActions.cpp` (`TB-02`):** Added `bot->GetMap()` null check, `z > INVALID_HEIGHT + 1.0f`, and `ClampMoveToBossAnchor` before moving to `FaceAwaySpot`.
3. **LOW — `MovementActions.cpp` (`TB-03`):** Deferred `"possible targets"` scan until inside `if (leader && leader != bot)` to eliminate wasted work for solo/leader bots.
4. **LOW-MED — `RandomBotService.cpp` (`TB-01`):** Cached process RSS sample with a `5s` TTL via `WorldTimer::getMSTimeDiff`.
5. **MEDIUM — `brain/CompanionActivity.cpp`:** Expired travel target and cleared `IsCompanionJourney` on `TRAVEL_STATUS_PREPARE` cancel so bots do not stay stuck as `NativeBusy`.

### `mod-twow-azeroth-friend` (`dev`)
1. **HIGH — `AzerothFriendLivingBrain.{h,cpp}` & `AzerothFriendBrainPersistence.cpp`:** Added `GetAllMemories(botGuid)` so `SaveBotState()` stops wiping ALL peer-scoped memories (`peer_guid != 0`) from MariaDB.
2. **HIGH — `AzerothFriendBrainPersistence.cpp`:** Checked `BeginTransaction()` / `CommitTransaction()` return values and added `RollbackTransaction()` in `catch` blocks to avoid stranded thread-local transactions.
3. **MEDIUM — `AzerothFriendBrainPersistence.cpp`:** Guarded `std::isfinite(kv.second)` before `std::lround`.
4. **MEDIUM — `AzerothFriendPartyOrders.cpp`:** Wired `TortoiseBots::Brain::CancelCompanionTravel(*bot)`, `ai->DropQueuedMovementOrders()`, and `ai->StopMoving()` into `CancelScope::All` under `#if HAVE_TORTOISEBOTS` (reusing existing APIs; zero new circular includes or core changes).

## Verification Results
- Incremental `G4` Release build (`mangosd.exe` + `realmd.exe`): **`PASS`** (`53s`, `EXIT=0`)
- `TB` & `AF` `git diff --check`: **`PASS`**
- `AzerothFriendNext` `validate_addon.py`: **`PASS`** (`42` Lua, `1` XML, `0` errors)
- `AzerothFriendNext` `Tests/test_addon_suite.py`: **`31/31 PASS`** (`1.425s`)
- `mod-twow-azeroth-friend` `tools/tests/`: **`22/22 PASS`** (`0.026s`)
- Deterministic addon ZIP: `dist/AzerothFriendNext-1.3.0.zip` (`45` files, SHA-256 `b2137d0a964375a3f8bbfbe8904b366203b8080124d290d8740e0b69430d7118`)
- Live MariaDB / in-game Turtle WoW 1.18.1 (`7272`) & 1,000-bot benchmark: **`NOT RUN`**
