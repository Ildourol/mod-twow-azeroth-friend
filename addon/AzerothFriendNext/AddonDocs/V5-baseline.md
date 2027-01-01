# AzerothFriendNext — V5 Baseline Snapshot

- **Repository:** `development/modules/mod-twow-azeroth-friend` (`dev` branch)
- **Starting V4 Commit:** `a44ea86` (`feat(addon): add clean-sheet AzerothFriendNext v1.0.0 client addon`)
- **Pre-remake Removal Commit:** `6051502` (`chore(addon): remove legacy addon directory after clean-sheet replacement`)
- **Server Base (read-only):** `ae2f3fb` (`feat(persistence): wire MariaDB load/save for Living Brain and AI-MMO tables`)
- **Untracked local-only directories at baseline:** `addon/AzerothFriendNext/AddonDocs/`, `Tools/`, `dist/`
- **Target Client:** Vanilla 1.12.1 / Turtle WoW 1.18.1 (`## Interface: 11200`, Lua 5.0)
- **Total Runtime Files at Baseline:** `38` Lua files (`4,100+` lines), `1` XML (`Bindings.xml`), `1` TOC (`AzerothFriendNext.toc`), `1` notice (`THIRD_PARTY_NOTICES.md`)
- **V4 Release ZIP:** `dist/AzerothFriendNext-1.0.0.zip` (`41` files, SHA-256 `14aea5366f11543dcc36ae7b231fd4daf1912ceebf2a2f55d7429a30ead247fd`)

## Unmodified V4 Baseline Verification Results

| Check | Status | Details |
| --- | --- | --- |
| `Tools/validate_addon.py` | `PASS` | `38` TOC entries, `38` Lua files, `1` XML file, `0` errors |
| `Tests/test_addon_suite.py` | `PASS` | `8/8` tests passed (`0.639s`) |
| Reproducible ZIP determinism | `PASS` | Identical SHA-256 across two builds |
| In-game Turtle WoW 1.18.1 (`7272`) runtime | `NOT RUN` | No automated WoW client attached in this environment |
| Strict Lua 5.0 parser / global-leak check | `PENDING (V5)` | Adding to `validate_addon.py` in V5 to catch global `function Name()` leaks |
