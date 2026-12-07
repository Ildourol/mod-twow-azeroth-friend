# AGY3 Final Integration & Validation Report (Owner: AGY4)

## 1. Provenance & Integrated SHAs

| Component | Branch / Ref | Exact SHA | Role |
| --- | --- | --- | --- |
| Module baseline | `main` | `32644d2e8dd522a230278c312e58be27b494d0ca` | Immutable baseline |
| Lead support | `perf/mission-support` | `ca15b484e53228cb5605ec4170bf4718b3656887` | Owner FIFO world budget (`16` starts / `2 ms`), mission contract |
| AGY1 | `perf/agy1-native-ai` | `dc181febaafb4120f29000f6f2608c1e868d2c2f` | Lease suspension, NPC holds, combat preemption, movement progress |
| AGY2 | `perf/agy2-infrastructure` | `df92be1419f0efb14b53136376ade5d8ed4199c8` | Admission budget (`4`/tick + round-robin), HTTP abort checks, env scan dedup |
| AGY4 SQL | `perf/agy4-sql` | `7fca9501ebfeb21fd333a7555ea4605e0d14bb8d` | `PlanClaim` sargable predicates & step-0 short-circuit |
| `tortoise-wow` (read-only) | `1181dev` | `a4972d9a8e4e6a6233cf7292becb6997e3335aa5` | Read-only core reference & disposable build base |
| `TortoiseBots` (read-only) | `main` | `d12b858ff53da1b70a39b487738b78227255d4a1` | Read-only bots reference & disposable build base |
| Final integrated branch | `perf/agy3-integration` | Recorded in git log (`HEAD` after validation commit) | Combined integration + review fixes |

## 2. Independent Review Findings & Fixes Applied

1. **Expired NPC hold reacquisition (`src/AzerothFriendAiControl.cpp`, `AcquireNpcHold`)**:
   - *Before*: `if (it != _npcHolds.end() && now < it->second.expires)` fell through to the `else` branch when a hold had expired (`now >= it->second.expires`) but `ReleaseExpired()` had not yet called `ClearNpcHold()`. That re-snapshotted the hold's own injected `stay` as `hadStay = true` / `previousMovement = "stay"`.
   - *After*: Changed to `if (it != _npcHolds.end())`, refreshing `it->second.expires = expires` whenever no `ClearNpcHold()` restore has occurred yet, preserving the original pre-hold `hadStay` and `previousMovement`.
2. **Move progress destination approach & hard cap (`src/AzerothFriendActionDispatcher.cpp`, `TickActiveActions`)**:
   - *Before*: Checked only 2D displacement `hypot(pos - lastCheck) >= 1.5f`, allowing movement away from `(targetX, targetY)` or oscillation to extend `active.deadline`.
   - *After*: Computes `approachDist = hypot(lastCheck - target) - hypot(pos - target)` and requires `approachDist >= 1.5f` before advancing `lastCheck` and extending `active.deadline` up to `hardCap` (explicitly clamping `active.deadline` to `hardCap` and renewing the lease only when `extendedDeadline > active.deadline`).
3. **SQL `pending.step_index` signed subtraction (`src/AzerothFriendPlanClaim.h`, `BuildAzerothFriendPlanCleanupSql`)**:
   - *Before*: `AND prev.step_index = pending.step_index - 1` risked unsigned integer underflow (`ERROR 1690`) on `step_index = 0` if the optimizer evaluated the join arithmetic before `pending.step_index > 0`.
   - *After*: Changed to `AND prev.step_index = CAST(pending.step_index AS SIGNED) - 1` (and updated `tests/test_agy4_plan_claim_sql.py` accordingly).
4. **HTTP abort window before `client.send(req)` (`src/AzerothFriendNativeProvider.cpp`, `ExecuteRequest`)**:
   - *Before*: `ScopedClient scoped(&client)` ran after `shouldAbort()`, leaving a brief window where `Stop()` -> `CancelAllHttp()` could miss a newly constructed `httplib::Client`.
   - *After*: Added `if (shouldAbort())` immediately after `ScopedClient scoped(&client)`.
   - *Residual unproven*: Once `client.send(req)` enters OS DNS (`getaddrinfo`) or non-interruptible `connect` before a socket is registered in `httplib`, `client.stop()` cancellation remains **unproven** at runtime and is bounded only by `connectTimeoutSeconds` (clamped `>= 1s`).
5. **P0 hot path in `src/AzerothFriendLoader.cpp` (`AutoEnrollOwnedCompanions`)**:
   - *Fixed*: Converted the companion/owner rename `UPDATE` (`rec.botName != liveBotName`) from synchronous `CharacterDatabase.DirectPExecute` to asynchronous `CharacterDatabase.PExecute` with `sAFLiveState->RefreshBotControlAsync()`, eliminating a World-thread synchronous DB stall on rename.
   - *Deferred / Documented*: Stale `master_guid` rebind (`DirectPExecute` + `PQuery`) and `EnsureNativeCompanion` (shared with synchronous command/addon handlers in `AzerothFriendCommand.cpp` and `AzerothFriendMonitor.cpp`) remain synchronous on initial enrollment/rebind (gated by 15s `_autoEnrollRetry` backoff) because converting them to `DelayQueryHolderUnsafe` without breaking synchronous command callers requires coordinated `Command`/`Monitor` async refactoring.
6. **Config defaults review (`src/AzerothFriendConfig.cpp`, `conf/mod-twow-azeroth-friend.conf.dist`)**:
   - Verified no breaking config keys or default changes were introduced; `leaseEnable`, `actionStepTimeoutSeconds`, `actionQueuePollMs`, `actionQueueMaxInFlight`, `npcInteractHoldSeconds`, `connectTimeoutSeconds`, and `requestTimeoutSeconds` remain backward-compatible.

## 3. Before / After Gate Status

| Gate | Before (`perf/mission-support` / isolated worktree) | After (`perf/agy3-integration`) | Evidence / Command |
| --- | --- | --- | --- |
| Static structure (`verify_project.py`) | Module checks only; core/bots absent in worktree | **PARTIAL PASS** (module baseline, config UTF-8/no-BOM, no duplicate keys, loader entrypoint, Python AST 87 files, addon manifest 8 files PASS; core/bots baseline & `ScriptObjects.h` FAIL in isolated worktree because sibling repos are outside worktree) | `python -B tools/verify_project.py` |
| Python unit suite (`tools/tests`) | 414 tests passed in canonical workspace | **PASS (414/414)** against integrated worktree (with ignored test/fixture/doc support files copied locally) | `python -B -m unittest discover -s tools/tests -p "test_*.py" -q` (`7.002s`) |
| AGY4 SQL & AGY3 integration contract tests | 4/4 SQL tests passed on `perf/agy4-sql` | **PASS (8/8)** (4 SQL + 4 integration contract tests) | `python -B -m unittest tests/test_agy3_integration_contracts.py tests/test_agy4_plan_claim_sql.py -v` |
| Offline loopback HTTP fixture suite | Passed on `perf/mission-support` | **PASS** (`exit 0`, all offline HTTP probe scenarios) | `python -B tools/native_fixture_provider.py --opt-in --run-offline-suite` |
| Whitespace / conflict check | Clean | **PASS** (`exit 0`) | `git diff --check` |
| Disposable Release static build (`mangosd.exe`) | **NOT RUN** (`vswhere -latest` missed BuildTools) | **PASS** (`exit 0`, `9m52s`, MSVC 19.44.35228.0, `/m:1`, 0 module errors/warnings; `ModulesLoader.cpp` verified with `TortoiseBots` + `mod-twow-azeroth-friend`; disposable stage cleaned after verification) | `cmake -S <stage>\tortoise-wow -B <stage>\build -G "Visual Studio 17 2022" -A x64 -DMODULES=static -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake` + `cmake --build <stage>\build --config Release --target mangosd -- /m:1` |
| Live MariaDB / MySQL 8 `EXPLAIN ANALYZE` & step-0/gap SQL | **NOT RUN** | **NOT RUN** (no live DB server authorized/running) | Deferred to disposable DB validation |
| Live `mangosd` runtime, DNS/connect cancel, sanitizer & 10-min benchmarks | **NOT RUN** | **NOT RUN** (no live realm/client/benchmark run authorized) | Deferred to controlled test-server phase |

## 4. Compatibility & Rollback Instructions

- **Schema & Config Compatibility**: No new SQL migrations or config keys were added. Existing `azeroth_friend_bots`, `azeroth_friend_actions`, `claim_token`, and `mod-twow-azeroth-friend.conf` settings remain fully compatible.
- **Rollback**:
  1. Preserve existing `Server/etc/modules/mod-twow-azeroth-friend.conf` and Characters DB tables (`azeroth_friend_*`).
  2. Restore the previously archived `mangosd.exe` binary built from baseline `32644d2e8dd522a230278c312e58be27b494d0ca` (or reset a disposable build checkout to `32644d2e8dd522a230278c312e58be27b494d0ca`).
  3. No schema downgrade or data purge is required.
