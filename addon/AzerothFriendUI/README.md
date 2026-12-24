# AzerothFriend UI Addon (Turtle WoW 1.18.1 / Interface 11200)

**AzerothFriend UI** provides a companion roster, controls, and detailed telemetry for Turtle WoW `1.18.1` (`## Interface: 11200`, Lua 5.0).

Open Detailed Telemetry with `/af` or the minimap spyglass. Select a companion in the roster to see its status and issue commands. The same window contains all nine diagnostic tabs and sidebar shortcuts for **Use Target**, **Goals**, and **Settings**.

## Files
- `AzerothFriendUI.toc` (`## Interface: 11200`, `## SavedVariables: AzerothFriendUIDB`)
- `AzerothFriendProtocol.lua` (`[AF1]` chunk decoder, JSON object decoder, Lua 5.0 compatibility helpers)
- `AzerothFriendMonitor.lua` (`ToggleAzerothFriendMonitor()` compatibility shim)
- `AzerothFriendUI.lua` (9-tab `AzerothFriendMasterFrame`, floating panels, minimap button, roster, Bot API v1, `ChatFrame_OnEvent` / `AddMessage` filter, slash commands)
- `AzerothFriendUI.xml` (1.12.1 XML frame definitions for all 5 floating frames and `AzerothFriendMasterFrame` with 9 tabs)
- `AzerothFriendGoals.lua` (`/af goals` panel and goal/autonomy slash dispatch)

## Tabs (`AzerothFriendMasterFrame`)
1. `Overview`
2. `Context`
3. `Mindset`
4. `Actions`
5. `Bot API v1`
6. `Thoughts`
7. `Travel`
8. `Planner`
9. `Events`

## Slash Commands
- `/af`, `/azerothfriend`, `/friend` (HUD toggle and subcommands: `overview`, `context`, `debug`, `actions`, `api`, `thoughts`, `travel`, `planner`, `events`, `goals`, `suggest`, `action`, `grind`, `attack`, `follow`, `stay`, `flee`, `loot`, `rest`, `rpg`, `accept`, `reward`, `co`, `open`, `trainer`, `mode`, `claim`, `release`, `mindset`, `sync`, `minimap`, `layout`, `reset`)
- `/afm`, `/afmonitor`, `/oapm`, `/om` (Monitor toggle)
- The spyglass icon is visible on the minimap by default. Left-click to toggle the HUD, right-click to switch layouts, or drag to move it. Use `/af minimap` to show or hide it.
