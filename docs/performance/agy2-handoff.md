# AGY2 Performance Handoff

- **Branch**: `perf/agy2-infrastructure`
- **Baseline SHA**: `32644d2e8dd522a230278c312e58be27b494d0ca`
- **Reference SHAs**:
  - `tortoise-wow`: `a4972d9a8e4e6a6233cf7292becb6997e3335aa5`
  - `TortoiseBots`: `d12b858ff53da1b70a39b487738b78227255d4a1`
- **Owned Scope**: `src/AzerothFriendNativeProvider.*`, `src/AzerothFriendEnvironment.*`, `src/AzerothFriendLoader.cpp` (audited, not modified), scoped non-build tests (`tests/test_agy2_perf.py`, gitignored).

---

## 1. Verified & Implemented P0/P1 Fixes

### 1.1 `src/AzerothFriendNativeProvider.h` / `.cpp`
1. **Shutdown / Reload HTTP Cancel Race (P0)**:
   - *Finding*: `NativeProviderService::Stop()` sets `_stopping = true`, increments `_generation`, and calls `CancelAllHttp()` before joining `_workers`. In `tortoise-wow/src/shared/httplib.h`, `ClientImpl::stop()` only shuts down sockets when `socket_requests_in_flight_ > 0`. A worker that popped a request from `_requests` right before `Stop()` had not yet constructed `ScopedClient(&client)` or entered `client.send(req)`, risking a 20–30s hang on shutdown/reload.
   - *Fix*: Added `stopping` and `currentGeneration` checks in `WorkerLoop()` and `ExecuteRequest()` (prior to `httplib::Client` construction and inside `req.response_handler`, `req.content_receiver`, and `req.progress`). Also clamped `connectTimeoutSeconds` and `requestTimeoutSeconds` to `>= 1` before configuring `httplib::Client`.
2. **Per-Tick Admission Budget & Round-Robin Fairness (P1)**:
   - *Finding*: `ScheduleNextPlans()` iterated `controlled` in fixed order and could build up to `kMaxNativeQueue` (32) full `NativeBotSnapshot` payloads (including `RefreshForBot`, `CollectBoundedNearbyNpcs`, `BuildPlannerNavJson`, `BuildBoundedActiveQuestsJson`, and bag/durability scans) in a single world tick, while potentially starving bots later in the list if the queue filled.
   - *Fix*: Separated cheap eligibility checks from snapshot construction, capped snapshot admissions per tick to `kMaxAdmissionsPerTick = 4`, prioritized `hasPendingOwnerCommand` bots first, and added round-robin cursor `_nextScheduleCursorGuid` for regular autonomous replans.
3. **System Prompt Rebuild & Sanitization per Request (P1)**:
   - *Finding*: `ExecuteRequest()` rebuilt and UTF-8-sanitized the ~4KB dynamic system prompt from `AzerothFriendActionRegistry::QueuedCatalog()` on every HTTP request.
   - *Fix*: Added a `thread_local` cache in `ExecuteRequest()` keyed by `(cfg.maxPlanSteps, cfg.thinkingBracket)`.

### 1.2 `src/AzerothFriendEnvironment.h` / `.cpp`
1. **Redundant Grid Scans & JSON Serialization on `UpdateBotEnvironment` (P0/P1)**:
   - *Finding*: On every `deltaTriggered` tick, `UpdateBotEnvironment()` called `BuildLightEnvironmentJson(bot)` unconditionally (even when `storageMode != 1` and checkpoint was not due), then `PublishLiveState(bot)` rebuilt vitals/surroundings/owner JSON, and `BroadcastTelemetry(bot)` ran `CollectNearbyCandidates()` and `CollectSelfContext()` yet again—resulting in up to 3 full `Cell::VisitGridObjects` + LOS scans per bot on a single tick.
   - *Fix*: Introduced private `AzerothFriendEnvironment::TickCache` and internal `*Cached` helpers (`BuildSurroundingsJsonCached`, `BuildLightEnvironmentJsonCached`, `PublishLiveStateCached`, `BroadcastTelemetryCached`). `envJson` is only materialized when `storageMode == 1` or checkpoint is due, and `candidates`, `vitalsJson`, `surroundingsJson`, `ownerJson`, and `selfContext` are computed at most once per `UpdateBotEnvironment` tick.
2. **LOS Raycast Ordering in `CollectNearbyCandidates` (P1)**:
   - *Finding*: `CollectNearbyCandidates()` called `bot->IsWithinLOSInMap(c)` on every creature in range before filtering out dead non-lootable corpses and skipped neutral civilians.
   - *Fix*: Moved cheap dead/lootable/type/neutral-civilian filters ahead of `bot->IsWithinLOSInMap(c)`.

---

## 2. Verified / Disproven Paths

- **`NativeProviderService::CollectBoundedNearbyNpcs`**: Verified already checks cheap filters (`dist`, `CREATURE_TYPE_CRITTER`, `UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_NOT_SELECTABLE`, `IsValidAttackTarget`, `IsFriendlyTo`) before `IsWithinLOSInMap(c)`.
- **`NativeProviderService::_diagnostics`**: Verified only mutated and read on the world thread (`ScheduleNextPlans`, `DrainResponses`, `HandoffAllTrackedBots`, `GetDiagnostics`).
- **`NativeProviderService::_botStatesMutex`**: Only accessed on the world thread (`Update`, `DescribeCompanion`, `HasCommittedPlan`, `NotifyChatHeard`, `HandoffAllTrackedBots`); workers only touch `_mutex` (`_requests`, `_responses`, `_inFlightBots`).
- **Secret Redaction**: Verified `ExecuteRequest()` does not log `apiKey` and redacts `apiKey` via `RedactSecret()` on transport/exception error strings.
- **Stale Generation & Control Revision Handling**: Preserved unchanged in `DrainResponses()`.

---

## 3. SQL Path Inventory & Proposals

| File | Location | API & Mode | Purpose | Proposal |
| --- | --- | --- | --- | --- |
| `AzerothFriendNativeProvider.cpp` | `NotifyChatHeard:1739` | `CharacterDatabase.PExecute` (async) | Interrupt pending `native-%` actions on owner command | Keep as-is (event-driven, async). |
| `AzerothFriendNativeProvider.cpp` | `CancelAndHandoffBot:1759` | `CharacterDatabase.PExecute` (async) | Interrupt `pending`/`in_progress` `native-%` actions on handoff | Keep as-is (state transition, async). |
| `AzerothFriendNativeProvider.cpp` | `DrainResponses:2628,2658` | `CharacterDatabase.PExecute` + `Execute` (async) | Supersede pending `native-%` actions and batch-insert new plan steps | **Proposal (AGY1/AGY4)**: Wrap `UPDATE` + `INSERT` in a single async transaction (`BeginTransaction`/`CommitTransaction`) or single multi-statement batch if dispatcher contract allows, to prevent partial visibility between statements. |
| `AzerothFriendEnvironment.cpp` | `BroadcastNativeSuggestions:817,825` | `CharacterDatabase.PExecute` (async) | Update goals and upsert `azeroth_friend_suggestion_result` | Keep as-is (command-driven, async). |
| `AzerothFriendEnvironment.cpp` | `SaveEnvironmentCheckpoint:1093` | `CharacterDatabase.Execute` (async) | Upsert `azeroth_friend_state` | Keep as-is (throttled by `environmentCheckpointSeconds`, async). |
| `AzerothFriendLoader.cpp` | `AutoEnrollOwnedCompanions:232,265,270` | `DirectPExecute` + `PQuery` (**sync** on world tick) | Update renamed bot/master names; rebind stale `master_guid` and verify | **Proposal (AGY4/Lead)**: Convert rename `UPDATE` (line 232) to async `PExecute`, and convert stale-owner rebind + verification (lines 265-270) to `AsyncQueryUnsafe` / `DelayQueryHolderUnsafe` so world ticks never block on `SqlConnection::Lock`. Left untouched in AGY2 since `Loader` edit was not required for P0/P1 NativeProvider/Environment fixes. |

---

## 4. Exact Interface Changes

- **Public interfaces**: **None**. All public signatures on `AzerothFriend::NativeProviderService` and `AzerothFriendEnvironment` are preserved unchanged.
- **Private additions**:
  - `AzerothFriendNativeProvider.h`: added `uint32 _nextScheduleCursorGuid = 0;` and 4-arg private overload `ExecuteRequest(cfg, snap, stopping, currentGeneration)`.
  - `AzerothFriendEnvironment.h`: added private `struct TickCache;` and private helpers `BuildSurroundingsJsonCached`, `PublishLiveStateCached`, `BroadcastTelemetryCached`, `BuildLightEnvironmentJsonCached`.

---

## 5. Validation & Residual Issues

- **Validation run (non-build)**:
  - `python -B -m unittest tests/test_agy2_perf.py -v`: **5/5 passed** (`0.007s`).
  - `git diff --check`: **exit 0** (no whitespace/conflict issues).
  - Note: `tools/verify_project.py` is gitignored and not present in the isolated T3 worktree.
- **Residual / Deferred**:
  - C++ compilation/linkage (static TortoiseBots and no-bots/dynamic modes) and live server/DB/LLM runtime verification remain deferred per non-build policy.
  - `EvaluateProactiveLeader` (`s_ownerIdle` static map) still retains entries for offline owners until restart (minor memory footprint).
