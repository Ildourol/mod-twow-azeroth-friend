# AGY4 SQL Infrastructure Handoff

## Branch and Reference SHAs

- **Worktree branch**: `perf/agy4-sql`
- **Base commit**: `32644d2e8dd522a230278c312e58be27b494d0ca`
- **Read-only sibling `tortoise-wow` HEAD**: `a4972d9a8e4e6a6233cf7292becb6997e3335aa5`
- **Read-only sibling `TortoiseBots` HEAD**: `d12b858ff53da1b70a39b487738b78227255d4a1`

## Scope and Ownership

- **Edited**:
  - `src/AzerothFriendPlanClaim.h`
  - `tests/test_agy4_plan_claim_sql.py` (distinct SQL contract/predicate test)
  - `docs/performance/agy4-handoff.md` (this handoff)
- **Not edited (AGY1-owned)**: `src/AzerothFriendActionDispatcher.cpp` / `.h`
- **Schema / runtime / build**: No schema changes, no runtime changes, no compile/configure, no push.

---

## Trace Summary

1. **External durable command queue & claim polling**:
   - `AzerothFriendActionDispatcher::PollActionQueue` (`src/AzerothFriendActionDispatcher.cpp:787-877`) polls every `actionQueuePollMs` (default `1000` ms) up to `actionQueueMaxInFlight` (default `4`, counting `_pendingClaims.size() + _activeActions.size()`).
   - For each eligible online, unclaimed bot, it builds a 3-slot `SqlQueryHolder(rec.botGuid)` (`cleanupSql`, `updateSql`, `selectSql`) and submits it via `CharacterDatabase.DelayQueryHolderUnsafe(&AzerothFriendActionDispatcher::OnActionClaimed, holder, rec.botGuid)`.
2. **Core `DelayQueryHolderUnsafe` & callback execution**:
   - `Database::DelayQueryHolderUnsafe` (`tortoise-wow/src/shared/Database/DatabaseImpl.h:293-299`) sets `cb->threadSafe = false` and calls `SqlQueryHolder::Execute` -> `Database::AddToSerialDelayQueue` (`Database.cpp:590-603`), routing the holder to async worker `botGuid % m_numAsyncWorkers` (`m_serialDelayQueue`).
   - `SqlQueryHolderEx::Execute` (`SqlOperations.cpp:297-317`) runs all 3 queries sequentially under `LOCK_DB_CONN(conn)` without a SQL transaction, then enqueues the callback to `SqlResultQueue`.
   - `SqlResultQueue::Update(timeout)` (`SqlOperations.cpp:110-149`), invoked from `World::Update` (`World.cpp:3727` with `CONFIG_UINT32_ASYNC_QUERIES_TICK_TIMEOUT`), executes `!IsThreadSafe()` callbacks serially on the World thread.
3. **Token guard & recovery**:
   - Claim tokens (`_bootNonce`-`botGuid`-`_claimSeq`) guard all status/outcome writes via `WriteTokenGuardedStatus` (`WHERE id = {} AND status = 'in_progress' AND claim_token = '{}'`).
   - `Shutdown()` increments `_generation` and preserves `_pendingClaims` so in-flight callbacks record `interrupted_shutdown`; `Initialize()` clears `_pendingClaims` (causing late callbacks to record `interrupted_stale_claim`) and runs startup cleanup on `status = 'in_progress' AND claim_token IS NOT NULL`.

---

## Actionable Root Causes vs Disproved Leads

### Actionable Root Causes (Fixed in `src/AzerothFriendPlanClaim.h`)

1. **Non-sargable predecessor step math and `<=>` joins in `BuildAzerothFriendPlanCleanupSql`**:
   - Previously, `LEFT JOIN azeroth_friend_actions member` and `prev` used `<=>` (null-safe equal) on `plan_id` and `control_revision` without guarding `pending.plan_id IS NOT NULL AND pending.plan_id <> '' AND pending.control_revision IS NOT NULL`, and `prev` used `prev.step_index + 1 = pending.step_index` without `pending.step_index > 0`.
   - Fixed by guarding `pending.plan_id IS NOT NULL`, `pending.plan_id <> ''`, `pending.control_revision IS NOT NULL` in both `ON` clauses, using `=` instead of `<=>` (allowing clean `idx_plan` / `idx_actions_active` lookup; malformed NULL/empty rows are already interrupted by the `WHERE` clause), and replacing `prev.step_index + 1 = pending.step_index` with `pending.step_index > 0 AND prev.step_index = pending.step_index - 1`.
2. **Unconditional correlated `predecessor` subquery for `step_index = 0` in `BuildAzerothFriendPlanClaimSql`**:
   - Previously, `(SELECT COUNT(DISTINCT predecessor.step_index) ...)` executed even for `p.step_index = 0` (all single-step plans and step 0 of multi-step plans).
   - Fixed by short-circuiting `p.step_index = 0 OR (...)` and ordering `predecessor.status = 'completed'` / `predecessor.plan_id = p.plan_id` with `idx_actions_active (bot_guid, status, plan_id, step_index)`.

### Actionable Findings (AGY1-Owned Dispatcher — Not Edited)

1. **Unconditional 3-query `DelayQueryHolderUnsafe` poll on idle bots** (`src/AzerothFriendActionDispatcher.cpp:787-877`):
   - Every `actionQueuePollMs` (1000 ms), up to `actionQueueMaxInFlight` idle bots each submit a 3-query `SqlQueryHolder` and schedule a World-thread `SqlResultQueue` callback even when `azeroth_friend_actions` has 0 pending rows.
2. **Async queue split between `Execute`/`PExecute` and `DelayQueryHolderUnsafe`** (`Database.cpp:424` vs `590-603`, `SqlDelayThread.cpp:90-111`):
   - `WriteTokenGuardedStatus` (`line 486`) and `CancelOwnerPlan` (`line 1500`) use `CharacterDatabase.Execute`/`PExecute` (`m_delayQueue`, shared across all async workers), while `PollActionQueue` (`line 868`) uses `DelayQueryHolderUnsafe` (`m_serialDelayQueue` on worker `botGuid % m_numAsyncWorkers`). When `m_numAsyncWorkers > 1`, a completion/cancel update on `m_delayQueue` can lag behind a subsequent `m_serialDelayQueue` claim poll, causing a 1-poll stall (safe due to `NOT EXISTS (... 'in_progress')` and `control_revision` checks, but adds latency).

### Disproved Leads

- **Thread-safety bug in `DelayQueryHolderUnsafe` callback**: Disproved. `cb->threadSafe = false` routes `OnActionClaimed` to `_threadUnsafeWaitingQueries` on the World thread (`SqlResultQueue::Update`), matching `_pendingClaims` / `_activeActions` / `sObjectAccessor` thread affinity.
- **Shutdown/restart claim leak**: Disproved. `Shutdown()` keeps `_pendingClaims` so late callbacks write `interrupted_shutdown`, and `Initialize()` interrupts leftover `in_progress` tokened rows using `idx_actions_completion (status, completed_at)`.
- **Missing `claim_token` column or index**: Disproved. Both `00000000_azeroth_friend_tables.sql` and `2026_11_26_azeroth_friend_action_claim_token.sql` define `claim_token`, `claimed_at`, and `idx_actions_claim_token (bot_guid, status, claim_token)`.

---

## Independent Patch / Notes for AGY1 (`src/AzerothFriendActionDispatcher.cpp`)

If AGY1 wants to reduce idle MySQL polling overhead without changing schema or claim safety:

```diff
--- a/src/AzerothFriendActionDispatcher.cpp
+++ b/src/AzerothFriendActionDispatcher.cpp
@@ -789,6 +789,9 @@ void AzerothFriendActionDispatcher::PollActionQueue(uint32 diff)
     if (!IsActionQueueEligible())
         return;
 
+    // Note for AGY1: consider adaptive idle backoff per botGuid when
+    // HandleActionClaimed receives res == nullptr, reset on owner command,
+    // native plan insert, or bot event, to avoid 3-query polls on idle bots.
     _pollTimer += diff;
     if (_pollTimer < sAzerothFriendConfig->actionQueuePollMs)
         return;
```

Additionally, if `CharacterDatabase` runs with `m_numAsyncWorkers > 1`, routing `WriteTokenGuardedStatus` / `CancelOwnerPlan` through a serial operation keyed by `botGuid` (or batching `NativeProviderService` supersede + insert into a single `SqlTransaction`) eliminates cross-worker reordering against `DelayQueryHolderUnsafe(botGuid)`.

---

## Disposable Integrated Build & Benchmark Prerequisites (Read-Only Check)

- **Present**:
  - `Python 3.12.10`
  - `C:/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe` (present, `-latest` returned no VS installation)
  - Sibling repos `tortoise-wow` (`a4972d9a8e4e6a6233cf7292becb6997e3335aa5`) and `TortoiseBots` (`d12b858ff53da1b70a39b487738b78227255d4a1`)
  - `mod-twow-azeroth-friend.cmake` (static `DISCOVERY`/`POST_TARGETS` module hook, `HAVE_TORTOISEBOTS=1` when `TortoiseBots` is static)
- **Missing on `PATH` / standard locations**:
  - `cmake`, `ninja`, `mysql`, `mysqld`, Visual Studio / MSVC build tools (`vswhere -latest` empty; `C:/Program Files/CMake/bin/cmake.exe` and `C:/Program Files/MySQL` absent).
- **Operator server tree**: Not modified or probed beyond module-local static checks.

---

## Verification

- `python -B tests/test_agy4_plan_claim_sql.py -v`: **4 tests passed** (`0.002s`).
- `git diff --check`: verified clean whitespace/line endings.
- `tools/verify_project.py`: not present in this isolated git worktree (ignored in `.gitignore`).

## Blockers

- No C++ compiler, CMake, or MySQL 8 server binary available on `PATH` in this environment; integrated compilation, linkage, and live `EXPLAIN ANALYZE` / throughput benchmarks are deferred to a disposable build/DB environment.
