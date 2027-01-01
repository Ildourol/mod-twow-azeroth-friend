# Third-Party Notices — AzerothFriendNext

`AzerothFriendNext` is an original, clean-sheet Vanilla 1.12.1 / Turtle WoW 1.18.1 (Lua 5.0) client addon.

- **No third-party source code copied.**
- **No third-party textures, icons, fonts, or proprietary game data bundled.** Uses standard Blizzard client fonts and built-in `Interface\Buttons\WHITE8X8` / `Interface\Tooltips\*` textures only.
- **No legacy addon code, assets, or SavedVariables referenced or copied.**

## Architectural Concept References (No Code Copied)
- `shagu/pfUI` (MIT) — pure-Lua 5.0 `CreateFrame` modularity and lifecycle pattern.
- `shagu/pfQuest` / `shagu/pfQuest-turtle` (MIT) — Turtle-specific optional coexistence pattern.
- `shagu/ShaguTweaks` (MIT) — lightweight opt-in UX philosophy.
- `ike3/mangosbot-addon` `1.12` (GPL-2.0) — keybound quick-command UX concept.
- `azcguy/PlayerbotsPanel` (GPL-3.0) — decoupled UI vs. transport broker concept.
- `Total-RP/Total-RP-3` (Apache-2.0) — throttled transport and chunk-reassembly hygiene concepts.
- `Ildourol/TortoiseBotsManager` (MIT) — Vanilla Turtle WoW companion panel UX concept.
