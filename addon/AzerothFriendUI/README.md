# AzerothFriend UI Addon (Turtle WoW 1.18.1 / Interface 11200)

**AzerothFriend UI** provides a companion roster, controls, and detailed telemetry for Turtle WoW `1.18.1` (`## Interface: 11200`, Lua 5.0).

Open Detailed Telemetry with `/af` or the minimap spyglass. Select a companion in the roster to see its status and issue commands. The same window contains all four merged diagnostic tabs and sidebar shortcuts for **Use Target**, **Goals**, and **Settings**.

## Files
- `AzerothFriendUI.toc` (`## Interface: 11200`, `## SavedVariables: AzerothFriendUIDB`)
- `AzerothFriendProtocol.lua` (`[AF1]` chunk decoder, JSON object decoder, Lua 5.0 compatibility helpers)
- `AzerothFriendMonitor.lua` (`ToggleAzerothFriendMonitor()` compatibility shim)
- `AzerothFriendUI.lua` (4-tab merged `AzerothFriendMasterFrame`, floating panels, minimap button, roster, Bot API v1, `ChatFrame_OnEvent` / `AddMessage` filter, slash commands)
- `AzerothFriendFavorites.lua` (Saved quick-command favorite slots with Bot API v1 dispatch hooks)
- `AzerothFriendUI.xml` (1.12.1 XML frame definitions for all 5 floating frames and `AzerothFriendMasterFrame` with 4 merged tabs)
- `AzerothFriendGoals.lua` (`/af goals` panel and goal/autonomy slash dispatch)
- `AzerothFriendInspector.lua` (Companion Inspector: action results, non-secret native diagnostics, 19-slot gear, paginated bags, and crafting inspector)
- `AzerothFriendClassGrids.lua` (Class & Buffs sub-views: Paladin Blessing Grid, Shaman Totem Picker & Presets, Class Choices, and Economy & Errands)
- `AzerothFriendAiMmo.lua` (AI-MMO & Living Brain control window with 9 tabs: `Drives`, `Toggles`, `Budget`, `LLM & API`, `Behavior`, `Logs`, `Gates`, `Journal`, `Brain`, including autonomy level controls `0..4`, Brain Inspector telemetry, the `PAUSE PAID LLM` panic button, and status refresh)

## Tabs (`AzerothFriendMasterFrame`)
1. `Overview & Context` (`AzerothFriendMasterTab1`)
2. `Mindset & Thoughts` (`AzerothFriendMasterTab3`)
3. `Planner & Events` (`AzerothFriendMasterTab8`)
4. `Bot API v1` (`AzerothFriendMasterTab5`)

## Slash Commands
- `/af`, `/azerothfriend`, `/friend` (HUD toggle and subcommands: `overview`, `context`, `debug`, `actions`, `api`, `thoughts`, `travel`, `planner`, `events`, `goals`, `suggest`, `action`, `grind`, `attack`, `follow`, `stay`, `flee`, `loot`, `rest`, `rpg`, `accept`, `reward`, `co`, `open`, `trainer`, `mode`, `claim`, `release`, `mindset`, `sync`, `minimap`, `layout`, `reset`)
- `/afm`, `/afmonitor`, `/oapm`, `/om` (Monitor toggle)
- `/afi`, `/afinspect` (Companion Inspector: `gear`, `bags`, `diag`)
- `/afai`, `/afa`, `/afaimmo` (AI-MMO & Living Brain control window toggle; optional subcommands: `drives`, `flags`/`toggles`, `options`/`budget`, `api`/`llm`, `behavior`/`tools`, `logs`, `gates`, `diary`/`journal`, `brain`/`inspector`, `refresh`)
- The spyglass icon is visible on the minimap by default. Left-click to toggle the HUD, right-click to switch layouts, or drag to move it. Use `/af minimap` to show or hide it.
