# V9 Audit & Repair Ledger — Azeroth Friend + TortoiseBots Extended

## Baseline & Final SHAs
- `development/core` (`main`, read-only untouched): `149f50fc81abeef26d1605bb3caf3183cbb3c938`
- `development/modules/mod-twow-azeroth-friend` (`dev`, unchanged in V9 after V8 fixes): `f0ad9b5e25fcddd0cb59ffb3543565bd07237154`
- `development/TortoiseBots-extended` (`dev`): baseline `ba4420452305f7c3fc9eb33ff5d6f530e9d9964f` -> V9 commit (not pushed; awaiting authorization)

## Confirmed & Fixed TortoiseBots Defects (`TB-01`..`TB-06`)

| ID | Area | Finding | Fix Applied | Status |
| --- | --- | --- | --- | --- |
| `TB-01` | `runtime/RandomBotService.cpp` | Passed hardcoded `0` to `RssBudgetAllowsSpawn` | Added portable Windows `WorkingSetSize` / Linux `/proc/self/status` `VmRSS` reader; skips gate if unavailable | `FIXED` (`G4 PASS`) |
| `TB-02` | `DungeonActions.cpp`, `MovementActions.cpp` | Discarded `FaceAwaySpot` via `(void)` | Consumed validated `FaceAwaySpot` coordinates when `RaidCoordinationFallback` is enabled | `FIXED` (`G4 PASS`) |
| `TB-03` | `MovementActions.cpp` | Hardcoded `999.0f` for `nearestIdleMobYd` | Computed real nearest living non-combat hostile distance around loot target | `FIXED` (`G4 PASS`) |
| `TB-04` | `BattleGroundTactics.cpp` | Passed `(0, 1, lowHp)` to `ShouldAbortCapture` | Counted real nearby living enemy/ally players within `25 yd` of node; named fallback constant | `FIXED` (`G4 PASS`) |
| `TB-05` | `PullActions.cpp` | Checked 4 mana classes instead of healer role | Switched to `PlayerbotAI::IsHeal(member, true)` within `80 yd`, checking `GetMaxPower(POWER_MANA) > 0` | `FIXED` (`G4 PASS`) |
| `TB-06` | `QuestSiteSharePolicy.h`, `BuyAction.cpp`, `MaintenanceValues.cpp`, `VendorValues.cpp`, `conf/tortoise_bots.conf.dist` | Unchecked `uint32` add, missing reserve in 2 callers, 6 keys undocumented | Added `AddReserveSaturated`, applied to all 3 callers, documented all 6 default-OFF keys | `FIXED` (`G4 PASS`) |

## Verification Summary
- `G4` Release build (`mangosd.exe` + `realmd.exe`): **`PASS`** (`21s`, `EXIT=0`)
- `TortoiseBots-extended` `git diff --check`: **`PASS`**
- `AzerothFriendNext` `validate_addon.py`: **`PASS`** (`42` Lua, `1` XML, `0` errors)
- `AzerothFriendNext` `Tests/test_addon_suite.py`: **`31/31 PASS`** (`1.298s`)
- In-game Turtle WoW 1.18.1 (`7272`) runtime & 1,000-bot live load benchmark: **`NOT RUN`** (no live client/benchmark run requested in this pass).
