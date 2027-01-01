# AzerothFriendNext — External Research & Reference Matrix

Clean-sheet research performed without reading, searching, or referencing the legacy addon directory.

| Source | Branch/Status | 1.12/Lua 5.0 Compat | License | Key Ideas Adopted (Concept Only) |
| --- | --- | --- | --- | --- |
| `ike3/mangosbot-addon` | `1.12` | Yes | GPL-2.0 | Keybound quick commands (`follow`, `stay`, `regroup`, `stop`), target-aware controls |
| `azcguy/PlayerbotsPanel` | `main` | No | GPL-3.0 | Clean split between UI views and transport broker (`Transport.lua` / `Protocol.lua`) |
| `whipowill/wow-addon-playerbots` | default | No (3.3.5a) | Unverified | Movable command dashboard concept only (no code copied) |
| `shagu/pfQuest` | default | Yes | MIT | Event-driven updates, avoiding busy `OnUpdate` polling |
| `shagu/pfQuest-turtle` | default | Yes | MIT | Separating Turtle 1.18.1 specifics from core engine |
| `shagu/pfUI` | `master` | Yes | MIT | Pure-Lua 5.0 `CreateFrame` modularity, single global namespace, lifecycle loader |
| `shagu/ShaguTweaks` | `master`/`main` | Yes | MIT | Low-footprint opt-in UX |
| `mod-playerbots/mod-playerbots` | `master` | N/A (server) | GPL-2.0 | Capability taxonomy reference only |
| `Total-RP/Total-RP-3` | `main` | No (retail) | Apache-2.0 | Throttled transport, bounded chunk reassembly, strict sanitization (zero `loadstring`) |
| `Ildourol/TortoiseBots-extended` | `vmangos-bots` | N/A (server) | AGPL-3.0 / GPL-2.0 | Capability model (companions, roles, dungeons) |
| `Ildourol/TortoiseBotsManager` | default | Yes | MIT | Companion control panel UX concept |
