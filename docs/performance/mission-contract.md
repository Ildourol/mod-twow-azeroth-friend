# AzerothFriend performance mission contract

## Baseline and ownership

| Checkout | Immutable baseline |
| --- | --- |
| AzerothFriend | `32644d2e8dd522a230278c312e58be27b494d0ca` |
| tortoise-wow | `a4972d9a8e4e6a6233cf7292becb6997e3335aa5` |
| TortoiseBots | `d12b858ff53da1b70a39b487738b78227255d4a1` |

The campaign lead prepared this contract after the AGY3 launch returned an individual provider quota error. AGY3 remains the designated final integrator. Each role works in a separately prepared T3 checkout from the same base. Reference core and TortoiseBots source are read-only.

| Role | Branch | Write ownership |
| --- | --- | --- |
| AGY1 | `perf/agy1-native-ai` | AI control and leases, posture, existing dispatcher and action observation |
| AGY2 | `perf/agy2-infrastructure` | Native provider, environment, loader if needed for scheduling |
| AGY3 | `perf/agy3-integration` | Contract, integration, configuration and release evidence |
| AGY4 | `perf/agy4-sql` | SQL claim-builder fixes and persistence evidence. Dispatcher changes require a handoff. |
| Campaign lead | `perf/mission-support` | In-memory owner command queue and common baseline evidence |

Preserve the world-thread dispatcher and the public lease, planner and durable claim interfaces across branches. The world thread resolves owner, companion and target objects immediately before action dispatch. Planner workers receive value snapshots, stable IDs and revision/generation markers. Action steps use existing TortoiseBots hooks. Explicit commands and eligible native recovery/combat take priority over compatible strategic actions. The claim token and external row/status protocol remain stable.

## Source evidence to anchor comparison

- `mod-twow-azeroth-friend.cmake` sets `HAVE_TORTOISEBOTS` from static linkage for both modules. The existing server build cache records Visual Studio 17 2022 and the vcpkg toolchain at `C:/vcpkg/scripts/buildsystems/vcpkg.cmake`. That cache is evidence of a prior toolchain setup. A disposable integration build still needs its own pinned source, staging, build output and disposable realm data.
- Core `World::Update` invokes `WorldScript::OnUpdate` at `World.cpp:2863`. The module hook calls `DrainOnWorldUpdate`, `AzerothFriendActionDispatcher::Update` and `NativeProviderService::Update` before the one-second environment section. Core `World::UpdateResultQueue` advances the character, world and login result queues. Follow the individual enqueue and result callback contracts to classify each I/O call.
- `AzerothFriendConfig::Load` and the distributed config establish the lease enable/suspend/20 s values, action polling at 1000 ms, 4 in-flight slots, 500 ms module tick, 12 s action step timeout, 30-yard environment scan, 20 retained entities, LOS enabled, 5-yard delta and RAM storage. Source fallback and template both enable debug. The native planner defaults to a 30 s plan interval. The medium profile separately lists 20 s plans, 10 s cadence and 6 s autonomy ticks. A listed interval alone does not demonstrate a native update wait.
- `AzerothFriendAiControl::SuspendAutonomy` calls `PlayerbotAI::ResetStrategies(true)`. Inspect the particular lease callers and native persistence load before attributing an idle period or stall. `AzerothFriendShared.cpp` writes the diagnostic file under its ring mutex with debug enabled. Agent reports must separate source evidence of work from measured impact.
- `AzerothFriendBotQueue::DrainOnWorldUpdate` at baseline swaps and drains the full transient queue in one hook invocation. Admission caps it at 1024 commands, so it is bounded in memory while admitting a spike of up to 1024 executions in one update. The campaign lead's branch caps new dispatch starts at 16 per tick and stops starting commands after 2 ms have elapsed, except that an eligible tick permits its first command. Existing FIFO order, admission and ownership checks still apply. The deadline cannot interrupt an action already executing.

## Measurement and validation

Run `python -B tools/verify_project.py`, `python -B -m unittest discover -s tools/tests -p 'test_*.py' -q` where the local suite is present, and `git diff --check`. The local suite contains ignored files. Report the exact runner, revision, tests discovered and their result on each checkout. Candidate Release build commands, once a disposable core staging root is verified, are `cmake -S <dev-core> -B <dev-build> -G "Visual Studio 17 2022" -A x64 -DMODULES=static -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake` and `cmake --build <dev-build> --config Release --target mangosd`. Check the generated static module loader before building. Keep both revisions and all schema/test fixtures out of the operator server.

Compare module disabled, baseline enabled and integrated enabled on the same host, build mode, realm fixture, map/scenario, bot/owner population, seed when supported, DB placement and LLM fixture. Capture warm-up (2 minutes) separately and measure 10 minutes per run with three repeats if supported. Predeclare sample count, population, any absolute noise allowance and the spike threshold. Use monotonic elapsed time of the same world update boundaries and report p50/p95/p99/max in milliseconds with sample count. Core `PerformanceMonitor::ReportCPU` reports aggregate `WorldTick` values and min/max. Its aggregate output cannot recover percentiles.

For eligible native time, exclude explicit stay/hold, active rest, cooldown or scripted travel where waiting is expected, and offline/dead/claimed periods. Count module-attributable waiting only when a comparable native activity is eligible and prevented by module state. Compare native update opportunities and actual updates and track action dispatch delay in eligible executor ticks. Use a monotonic clock for lease age, backlog age and subsystem durations. Sample CPU/RSS outside the server process. Use aggregate counters for lease releases/orphans, admission, claims, saturation, denial and step outcomes. Keep debug sink settings equal across comparisons and collect no chat text or credentials.

Run the fast, delayed, unavailable and malformed loopback provider scenarios, durable SQL failure/recovery, crowded scans, buffered commands and native follow/combat/quest/loot/recovery/stay. Exercise controls through logout, death, map change and shutdown. Treat unmeasured gates as not run. Review the external queue after interruption for token-guarded transitions and ordering. Rollback must preserve existing storage and configurations and use an archived previous module build in a controlled environment. No live realm deployment, schema reset, or provider credentials are needed for the static or offline phase.

## Handoff for independent integration review

| Source | Commit | Evidence |
| --- | --- | --- |
| `perf/agy1-native-ai` | `dc181febaafb4120f29000f6f2608c1e868d2c2f` | Lease acquisition, NPC holds, combat preemption, movement progress. Five local source contracts passed. |
| `perf/agy2-infrastructure` | `df92be1419f0efb14b53136376ade5d8ed4199c8` | Admission budget, per-update sensing reuse, transport checks. Five local source contracts passed. |
| `perf/agy4-sql` | `7fca9501ebfeb21fd333a7555ea4605e0d14bb8d` | External SQL claim predicates. Four static SQL tests passed. |
| `perf/mission-support` | `67b5641f8c226d1a8b0319872341343071c103a3` | Owner queue budget. Baseline 413 tests and support branch 414 tests passed in the canonical workspace. Structural checks, port lint, immutability and offline loopback probe passed. |

Review these cases before publishing an integrated candidate:

- `AcquireNpcHold` on AGY1's branch refreshes a still-active record but snapshots the current movement for an expired record that still exists. This can record the hold's own `stay` as intentional. Refresh the original record when no restore occurred, or restore the old record before taking a fresh snapshot. Test a timer expiry and reacquisition between sweeps, an explicit `stay`, and lease/hold overlap. Movement deadline extensions currently count any 2D displacement. Test movement away from the destination and preserve a hard deadline.
- AGY2's abort callbacks run once HTTP reaches a response or content stage. A shutdown between the last check and opening a socket can still wait on a worker that entered DNS or connect. Keep the shutdown bound unverified and test cancellation in those phases. The separate stop/join and synchronous auto-enrollment SQL paths still need review. The admission cap bounds snapshot starts, while eligibility still iterates the controlled roster.
- AGY4's cleanup arithmetic uses an unsigned `step_index` column. Make `CAST(pending.step_index AS SIGNED) - 1` explicit before relying on predicate order to avoid unsigned underflow on step zero. Check fixture rows for step zero, gaps and malformed rows, then compare `EXPLAIN` and outcomes against the baseline on disposable MariaDB. Index use and short-circuit behavior are optimizer-dependent.

AGY3's launch hit its individual quota. Combined build, runtime integration, sanitizer and benchmark gates are not run. No branch was pushed or deployed. These review notes preserve separate role ownership and leave the final integration to AGY3.
