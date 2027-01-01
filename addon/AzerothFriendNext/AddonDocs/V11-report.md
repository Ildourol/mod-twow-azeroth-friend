# AzerothFriendNext V11 Report

## Summary
- Built permanent real-Lua-VM behavioral test suite (`Tests/test_lua_vm.py` via `lupa` / Lua 5.5 with Lua 5.0 shims): **11/11 PASS** (`0.096s`).
- Fixed `Core/Transport.lua` to preserve unescaped `rawBody` alongside display-escaped `body` on `FRIEND_GEAR`/`FRIEND_BAGS`/`FRIEND_CRAFT`/`FRIEND_CHOICES`, and fixed `Core/Protocol.lua` to deduplicate `AFUI L` rows inside `LB..LZ` snapshots.
- Wired remaining V5/V6 Core modules into interactive UI surfaces and bumped `AzerothFriendNext` to **`v1.4.0`**:
  - `UI/MinimapButton.lua`: draggable on minimap ring, persists `minimapAngle` to `AzerothFriendNextDB`.
  - `Features/Roster.lua`: `Core/Dossier.lua` (favorites, local tag, local note, recents, side-by-side compare).
  - `Features/Combat.lua`: `Core/Playbook.lua` (visual preview, dry-run zero traffic, confirmed execute, abort status).
  - `Features/Goals.lua`: `Core/Milestones.lua` (local milestone journal & view filter).
  - `Features/Settings.lua`: `Core/Profiles.lua` (save/apply/delete layout presets) & `Core/Recipes.lua` (add/toggle reminder recipes).
  - `Features/DiagnosticsView.lua`: live Command Queue inspector & `Cancel Head Q` button calling `AFN.Transport.CancelIntent`.
- Rebuilt deterministic release ZIP: `dist/AzerothFriendNext-1.4.0.zip` (`45` files, SHA-256 `648afdede0c656fbe5fe4131fa8679b648bb250c2008ce9f2142daff88de333e`).
- Staged latest `mangosd.exe` (`BCBEC502...`), `realmd.exe` (`E6DC3B22...`), and `AzerothFriendNext` (`v1.4.0`) into `server/`, removing old `server/addons/AzerothFriendUI`.
- Verified live MariaDB `10.11.20` peer-memory persistence round-trip (`peer_guid != 0`) and `ROLLBACK` safety, then cleanly removed synthetic test rows.
- Completed live `G5` startup smoke test with `MinRandomBots = 1000`, `MaxRandomBots = 1000`, then cleanly stopped all daemons and verified ports `3306`, `3724`, `8085` closed.

## Verification Matrix
| Check | Result | Evidence |
|---|---|---|
| `Tools/validate_addon.py` | PASS | `42` Lua, `1` XML, `0` errors |
| `Tests/test_addon_suite.py` | PASS | `31/31` (`0.872s`) |
| `Tests/test_lua_vm.py` (`lupa`) | PASS | `11/11` (`0.096s`) |
| Roster scale (Lua VM) | PASS | `1:0.04ms/353KB`, `5:0.18ms/360KB`, `20:0.34ms/386KB`, `40:0.57ms/421KB`, `200:2.66ms/571KB` |
| Deterministic ZIP (`1.4.0`) | PASS | `45` files, SHA-256 `648afdede0c656fbe5fe4131fa8679b648bb250c2008ce9f2142daff88de333e` |
| MariaDB peer memory round-trip | PASS | `peer_guid=0` & `peer_guid=888888002` inserted/selected; `ROLLBACK` preserved `2` rows; cleaned to `0` |
| Live `mangosd`/`realmd` 1,000-bot boot | PASS | Startup `1m 26s`, ports `3306/3724/8085` listening, `mangosd` `4616.7 MiB` RSS / `45.84s` CPU, `online 10/1000` ramp started |
| In-game Turtle WoW `1.18.1` (`7272`) UI smoke | NOT RUN | No game client launched (checklist below) |
| GitHub push | NOT RUN | Not authorized |

## Manual In-Game Checklist (Turtle WoW 1.18.1 / Build 7272)
1. Copy `server/addons/AzerothFriendNext` into your Turtle WoW client `Interface/AddOns/` folder (remove any old `AzerothFriendUI`).
2. Start server and log in. Verify no Lua errors on load and run `/afn selftest` -> expect `12/12 local checks OK`.
3. Drag the `AF` minimap button to a new angle, `/reload`, and confirm it stays at the saved `minimapAngle`.
4. Open **Roster**: click **List Bots**, select a companion, toggle **Fav**, save a **Tag** and **Note**, then type a second companion name and click **Compare**.
5. Open **Combat**: click **Dry-Run PB** (verify zero chat traffic sent), then **Run PB** and confirm the dialog. Test **Cancel All**.
6. Open **Goals**: type a milestone title, click **Log Milestone**, toggle **View: milestones**, and `/reload` to confirm persistence.
7. Open **Settings**: save a layout preset (`Save Preset`), change **High Contrast**, click **Apply Preset**, then click **Add Death Tip** and **Toggle Tip**.
8. Open **Diagnostics**: verify `Command Queue` depth and test **Cancel Head Q** after queuing multiple commands.
9. Open **Character**: click **Inspect Gear** on Bot A, then Bot B, and verify Bot A gear never appears under Bot B.
10. Open **Dialogue**: verify default mode is `LOCAL`, toggle to `PARTY` while solo and send a message -> confirm it saves as a `LOCAL` draft and never sends to `SAY`.
