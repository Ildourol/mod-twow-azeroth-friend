# AzerothFriendNext V6 (v1.2.0) — Reliability Audit, Fixes & Release Report

- **Starting V5 Commit:** `059ecdfcf62e00d5577ca10615b05a95dc72264e` (`v1.1.0`)
- **Release Package:** `dist/AzerothFriendNext-1.2.0.zip` (`45` runtime files, deterministic SHA-256 `5a34eedbc5e07b3bc9a442b5d6d9e50c36f264817c3bcf8c40d52560fc8320fc`)
- **Rollback Package:** `dist/AzerothFriendNext-1.1.0-baseline.zip` (`SHA-256 f9ae3163f45a7d695f829eaaf451eedfd2bc8d702786aa3ac8704811c22e6b05`)
- **Strict Scope:** `addon/AzerothFriendNext/**` only (zero server C++/SQL/config changes).

## Reliability Fixes (Sections 3.1–3.7)

| Section | Fix Applied | Files | Status |
| --- | --- | --- | --- |
| 3.1 Transport | Priority FIFO queue, emergency stop preemption + eviction slot, TTL expiry, per-intent cancel, `GetQueueSnapshot()`, clock-reset safety, accurate `FRIEND_ORDER_RESULT` stage parsing (`accepted`/`arrived` vs `declined`/`failed`/`interrupted`) | `Core/Transport.lua` | `FIXED` (automated tests `PASS`) |
| 3.2 Playbook | Verified verb allowlist (`ALLOWLIST_VERBS` + `ALLOWED_AIMMO_READ`), `@all` selector distinction, confirmation gate for mutations, dry-run zero-traffic preview | `Core/Playbook.lua`, `Core/CommandPalette.lua` | `FIXED` (automated tests `PASS`) |
| 3.3 Inspection Isolation | Keyed `FRIEND_GEAR`/`BAGS`/`CRAFT`/`CHOICES` by companion identity (`guid:<id>` or `name:<lower>`) so Bot A never appears under Bot B | `Core/Transport.lua`, `Features/Character.lua` | `FIXED` (automated tests `PASS`) |
| 3.4 Lifecycle | Removed duplicate `RuntimeInit` registration; added idempotent `Enable = AttachListeners` so re-enable restores handlers | `Core/RuntimeInit.lua` | `FIXED` (automated tests `PASS`) |
| 3.5 Persistence | Stopped future-schema downgrades, checked char schema independently, staged migrations on deep copy (no version bump on failure), made `ImportSettingsText` atomic | `Core/Persistence.lua` | `FIXED` (automated tests `PASS`) |
| 3.6 Protocol | Checked `LZ\t<count>` against buffered rows (reject truncated snapshots); added `REASSEMBLY_TTL_SEC = 30` stale-frame pruning | `Core/Protocol.lua` | `FIXED` (automated tests `PASS`) |
| 3.7 Extensions & Dialogue | Rolled back extension registration on `onEnable` failure; validated `PARTY` group availability without silently falling back to `SAY` | `Core/Extensions.lua`, `Features/Dialogue.lua` | `FIXED` (automated tests `PASS`) |
| 4.8 Self-Test & Queue Monitor | Added non-mutating `/afn selftest` + `Self-Test` button + queue depth/oldest-age/extension counts | `Core/Diagnostics.lua`, `Features/DiagnosticsView.lua` | `FIXED` (automated tests `PASS`) |

## Verification Matrix

- `Tools/validate_addon.py`: **`PASS`** (`42` TOC entries, `42` Lua files, `1` XML file, `0` errors)
- `Tests/test_addon_suite.py`: **`27/27 PASS`** (`0.804s`)
- `Tools/package_addon.py`: **`PASS`** (`45` files, deterministic SHA-256)
- In-game Turtle WoW 1.18.1 (`7272`) runtime smoke test: **`NOT RUN`** (no automated client attached).

## Manual In-Game Checklist (Pending)
1. Extract `AzerothFriendNext-1.2.0.zip` to `Interface\AddOns\AzerothFriendNext\`, remove old `AzerothFriendUI`.
2. Log in, type `/afn selftest` (confirm `PASS`) and `/afn`.
3. Test `Roster` -> `List Bots`, select companion, test `Brain` sync & `Character` inspection isolation across 2 bots.
4. Test `Dialogue` in `PARTY` mode while solo (confirm it saves as `LOCAL` draft instead of sending to `SAY`).
5. Test emergency `Stop` button, `/afn hud`, `/afn diag`, reload (`/reload`), and logout/login position persistence.
