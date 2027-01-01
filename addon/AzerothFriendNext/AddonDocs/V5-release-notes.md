# AzerothFriendNext v1.1.0 (V5) — Release Notes

- **Package:** `dist/AzerothFriendNext-1.1.0.zip` (`45` runtime files, deterministic SHA-256 `f9ae3163f45a7d695f829eaaf451eedfd2bc8d702786aa3ac8704811c22e6b05`)
- **Upgrade from v1.0.0:** Drop-in replacement; `AzerothFriendNextDB` / `AzerothFriendNextCharDB` migrate cleanly from schema `v1` to `v2` preserving all existing user settings.
- **Rollback:** Replace with `dist/AzerothFriendNext-1.0.0.zip` (`SHA-256 14aea5366f11543dcc36ae7b231fd4daf1912ceebf2a2f55d7429a30ead247fd`).
- **Key fixes:** Fixed 8 global `Refresh()` leaks + 12 forward calls, fixed `AFUI LIST` numeric class IDs / online states / `LB`-`LZ` pruning, defaulted Dialogue to private `LOCAL` drafts, added `SanitizeBotName`, added `AFN.Widgets.Confirm` for destructive actions, added bounded command send queue, handled `FRIEND_GEAR`/`BAGS`/`CRAFT`/`CHOICES`/`ORDER_RESULT`, saved/restored window & HUD positions, and added `v1 -> v2` schema migrations.
- **New modules:** `Core/Dossier.lua`, `Core/Playbook.lua` (with dry-run mode), `Core/Milestones.lua`, `Core/Extensions.lua`.
- **Verification:** `validate_addon.py` **`PASS`** (`42` Lua, `1` XML, `0` errors), `test_addon_suite.py` **`17/17 PASS`**. In-game client runtime: **`NOT RUN`**.
