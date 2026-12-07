# AGY1 Native AI Performance Handoff

## Provenance & Scope
- **Module**: `Ildourol/mod-twow-azeroth-friend`
- **Baseline SHA**: `32644d2e8dd522a230278c312e58be27b494d0ca`
- **Local Branch**: `perf/agy1-native-ai`
- **Read-Only Sibling References**:
  - `tortoise-wow`: `a4972d9a8e4e6a6233cf7292becb6997e3335aa5`
  - `TortoiseBots`: `d12b858ff53da1b70a39b487738b78227255d4a1`
- **Owned Files Modified**:
  - `src/AzerothFriendAiControl.cpp`
  - `src/AzerothFriendActionDispatcher.cpp`
  - `src/AzerothFriendPostureSelector.cpp`
- **Interfaces Preserved**: `AzerothFriendAiControl.h`, `AzerothFriendActionDispatcher.h`, `AzerothFriendPlanSteps.h`, `AzerothFriendPostureSelector.h` are unchanged; `NativeProvider` and `Loader` call sites require no signature changes. Durable SQL-facing `azeroth_friend_actions` status/result semantics are preserved.

## Confirmed P0 Issues & Fixes Implemented

1. **Broad lease suspension reset & expired-snapshot overwrite (`AzerothFriendAiControl.cpp`)**
   - **Root Cause**: `SuspendAutonomy()` in default `"suspend"` mode called `ai->ResetStrategies(true)` (`TortoiseBots/ai/playerbot/PlayerbotAI.cpp:4334`), which synchronously queries the DB (`sPlayerbotDbStore.Load(this)`), ends pull windows, and tears down/re-initializes all 4 AI engines before immediately wiping `BOT_STATE_NON_COMBAT`. Additionally, `Acquire()` overwrote `_leases[botGuid]` with `CopyStrategies(ai, ...)` from the already-suspended AI state if an expired lease had not yet been swept by `ReleaseExpired()`.
   - **Fix**: Removed `ai->ResetStrategies(true)` from `SuspendAutonomy()`; suspended only `BOT_STATE_NON_COMBAT` (`ClearStrategies`) and movement reactions (`-follow,-wander,-guard,-stay` on `BOT_STATE_REACTION`). Updated `Acquire()` to preserve the original `LeaseInfo` strategy snapshot when re-acquiring an uncollected expired lease.

2. **NPC dwell hold strategy loss & missing expiration restoration (`AzerothFriendAiControl.cpp`)**
   - **Root Cause**: `AcquireNpcHold()` forced `stay` across all three combat/non-combat/reaction engines, while `ClearNpcHold()` only removed `-stay` from `NON_COMBAT` and `REACTION`, leaving `BOT_STATE_COMBAT` with `stay` and leaving the bot with no movement strategy (`follow`/`wander`/`guard`). Moreover, `HasActiveNpcHold()` silently erased expired holds without restoring strategies, and `ReleaseExpired()` never swept `_npcHolds`.
   - **Fix**: Replaced bare `time_t` in `_npcHolds` with `NpcHoldInfo` (`expires`, `hadStay`, `previousMovement`). `AcquireNpcHold()` captures `hadStay` and `previousMovement` once per hold; `ClearNpcHold()` preserves intentional `stay` when `hadStay` is true and otherwise removes `stay` from all 3 engines and restores `previousMovement` (or `GetDefaultMovementStrategy()`) when not leased. `HasActiveNpcHold()` no longer erases expired entries; `ReleaseExpired()` sweeps expired `_npcHolds` and calls `ClearNpcHold(bot, "npc hold expired")` for online bots (or erases offline entries).

3. **Unbounded/blind movement deadlines & stalled lease renewal (`AzerothFriendActionDispatcher.cpp`)**
   - **Root Cause**: `TickActiveActions()` never read `BotActiveAction::lastProgressCheck`, `lastCheckX`, or `lastCheckY`: legitimate long moves timed out at `actionStepTimeoutSeconds` (default 12s) while stalled moves could not be distinguished from progressing moves for lease renewal.
   - **Fix**: In `TickActiveActions()`, for `AFStepKind::Move`, progress is checked every `>= 3s` using `movedDist = hypot(x - lastCheckX, y - lastCheckY)`. Only when `movedDist >= 1.5f` is `active.deadline` extended by `maxTimeout` up to a finite hard cap (`startTime + max(maxTimeout, min(maxTimeout * 4, 60))`, bounded by `active.expiresAt` if set) and the lease renewed for `(deadline - now) + 2`. When stalled (`movedDist < 1.5f`), neither deadline nor lease is extended, ensuring finite expiration alongside `PlanSteps` stuck failure (`stuckTicks >= 3`).

4. **Missing combat preemption for non-combat steps & NPC holds (`AzerothFriendActionDispatcher.cpp`, `AzerothFriendPostureSelector.cpp`)**
   - **Root Cause**: `AzerothFriendAiControl::IsInCombatSupremacy(bot)` was defined but unused. Active `Move`/`Wait` steps in `TickActiveActions()` held non-combat leases/stops even when the bot or owner entered combat, and `PostureSelector::EvaluateAndApplyWorldTick()` only checked `CheckOwnerTether()` on active NPC holds without preempting on combat.
   - **Fix**: `TickActiveActions()` now preempts `AFStepKind::Move` and `AFStepKind::Wait` when `IsInCombatSupremacy(bot)` is true, cancelling the step, releasing any lease, and recording `"interrupted"` with outcome `"interrupted_combat"`. `PostureSelector::EvaluateAndApplyWorldTick()` clears active NPC holds with `"combat_preemption"` when `ctx.botInCombat || ctx.ownerInCombat` (preserving intentional `stay` via `NpcHoldInfo::hadStay`).

## Disproven / Preserved Items
- `AzerothFriendAiControl::GetDowntimeRoutine()` / `NotifyMasterMoved()` do not trigger broad strategy resets or lease renewals; left untouched.
- `AzerothFriendAiControl::ApplyOwnerMode()` intentionally passes `retainStrategies = false` to `Release()` before `ApplyLeaseMode()`, ensuring non-combat class strategies cleared by a lease are restored before posture deltas apply.
- `PostureSelector::EvaluateContext()` continues to respect `ctx.leased` so `Professions`/claimed leases are not silently overwritten without proper `Release()`.

## Shared / AGY2 Proposals (No Out-of-Scope Edits Made)
- `PostureSelector::EvaluateAndApplyWorldTick()` runs `ScanTownServices()` (`Cell::VisitGridObjects` at 45y) every 1s for out-of-combat bots even when `townCooldownReady` is false or `fullAutomation` is off; gating `ScanTownServices()` behind `fullAutomation && townCooldownReady` (or caching scenario state) could reduce per-second grid-search cost if profiling shows it hot.
- `AzerothFriendAiControl::GetDowntimeRoutine()` is currently unreferenced in `src/`.

## Verification & Limitations
- `git diff --check`: **PASS** (0 issues).
- `python "C:/Users/Admin/AntigravityProfiles/Projects Twow/Turtle wow modules/mod-twow-azeroth-friend/tools/verify_project.py"`: **PASS** (config encoding/duplicates, loader, hook names, Python AST 89 files, addon manifest 8 files).
- `python -m unittest -v tests/test_agy1_native_ai_contracts.py` (local gitignored contract test): **PASS** (5/5 tests).
- **Limitations**: No CMake configure, C++ compilation, linkage, live DB, or live TortoiseBots server runtime test was executed (per campaign rules).
