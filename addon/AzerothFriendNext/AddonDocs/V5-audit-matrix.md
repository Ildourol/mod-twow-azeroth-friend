# AzerothFriendNext V5 — Audit Matrix & Issue Ledger

- **V4 Baseline:** `a44ea86` (`v1.0.0`, `38` Lua files, `8/8` tests `PASS`)
- **V5 Result:** `v1.1.0` (`42` Lua files, `17/17` tests `PASS`, `0` static errors)
- **Strict Allowlist:** `addon/AzerothFriendNext/**` only (zero server C++/SQL/config changes)

## Fixed Defects Ledger

| ID | Severity | Area | Root Cause | Status |
| --- | --- | --- | --- | --- |
| `V5-01` | `P0` | `Features/*.lua` | 8 tabs declared global `function Refresh()` clobbering `_G.Refresh` | `FIXED` (all `local` + validator rule added) |
| `V5-02` | `P0` | `Features/*.lua` | 12 forward calls to `Refresh()` before `local function Refresh()` | `FIXED` (switched to `AFN.Navigation.RefreshActive()`) |
| `V5-03` | `P1` | `Core/Protocol.lua` | `AFUI L\t` numeric class IDs (`1..11`) broke class colors | `FIXED` (`CLASS_ID_MAP`) |
| `V5-04` | `P1` | `Core/Protocol.lua` | `AFUI L\t` state strings (`idle`/`fighting`/`dead`) marked bots offline | `FIXED` |
| `V5-05` | `P1` | `Core/Protocol.lua` | `LB`/`LZ` list markers ignored (stale entries never updated) | `FIXED` (buffered reconciliation) |
| `V5-06` | `P1` | `Features/Dialogue.lua` | Drafts leaked to public `SAY`/`PARTY` + Enter did not clear box | `FIXED` (`LOCAL` default + clear on Enter) |
| `V5-07` | `P1` | `Core/Transport.lua` | Zero listeners for `FRIEND_GEAR`/`BAGS`/`CRAFT`/`CHOICES`/`ORDER_RESULT` | `FIXED` (stored & rendered in `Character.lua`) |
| `V5-08` | `P1` | `Core/Transport.lua` | Unescaped bot-name interpolation into `.af` commands | `FIXED` (`SanitizeBotName`) |
| `V5-09` | `P1` | `Core/Transport.lua` | `SendDotCommand` dropped throttled calls; `SendAfui` lacked channel fallback & length cap | `FIXED` (bounded send queue + guild/party/raid fallback) |
| `V5-10` | `P1` | `Core/Persistence.lua` | No `MIGRATIONS[fromVer]` loop (`v1 -> v2`) | `FIXED` (additive migration preserving V4 settings) |
| `V5-11` | `P1` | `Core/CommandPalette.lua` | `string.gsub` crashed if bot name contained `%` | `FIXED` (escaped `%` -> `%%`) |
| `V5-12` | `P1` | `UI/WindowManager.lua`, `UI/HUD.lua`, `RuntimeInit.lua` | Window/HUD positions and `showHud` never saved/restored | `FIXED` |
| `V5-13` | `P1` | `Core/Bootstrap.lua` | Failed modules marked initialized/enabled | `FIXED` |
| `V5-14` | `P2` | Destructive buttons | Missing confirmations on `Release`, `Accept All`, `Cancel All`, `Clear*` | `FIXED` (`AFN.Widgets.Confirm`) |
| `V5-15` | `P2` | `Core/RuntimeInit.lua` | Not registered as module (`Disable`/`Dispose` cleanup missing) | `FIXED` |
| `V5-16` | `P3` | `Features/Dashboard.lua` | Tight 8-button single row (2px slack) | `FIXED` (2x4 layout) |
| `V5-17` | `P3` | `Core/Integrations.lua`, `Core/Store.lua` | Fragile `_scanned` check & unguarded `UnitHealth`/`UnitMana` | `FIXED` |

## New V5 Modules Added
- `Core/Dossier.lua` (Feature A — companion notes, tags, favorites, recents, comparison)
- `Core/Playbook.lua` (Feature D — tactical command sequences + dry-run rehearsal, zero auto-retries)
- `Core/Milestones.lua` (Feature H — deduplicated addon-local adventure milestones)
- `Core/Extensions.lua` (Feature J — version-negotiated local extension registration API)

## Remaining / Untested
- In-game Turtle WoW 1.18.1 (`7272`) runtime test: **`NOT RUN`** (no automated client attached).
- Residual `P2`/`P3` polish: sidebar `ScrollFrame` (needed only past 18 tabs), draggable `MinimapButton`, and UI panels wired directly to `Dossier`/`Playbook`/`Milestones`/`Profiles`/`Recipes` APIs.
