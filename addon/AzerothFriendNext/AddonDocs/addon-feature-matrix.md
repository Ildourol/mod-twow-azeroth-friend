# AzerothFriendNext — Feature Matrix (A–W)

| Family | Classification | Status | Notes |
| --- | --- | --- | --- |
| A. Dashboard & HUD | `CLIENT` + `EXISTING_SERVER` | Automated-test verified | Active card, quick commands, emergency stop, movable HUD |
| B. Roster & Lifecycle | `EXISTING_SERVER` + `CLIENT` | Automated-test verified | Search/select, `AFUI LIST`, `.af claim`/`.af release` |
| C. Dialogue | `CLIENT` | Automated-test verified | Bounded log distinguishing speech/event/proposal/draft; voice optional |
| D. Personality, Memory, Relationships | `EXISTING_SERVER` | Automated-test verified | `BRAIN`/`PERS`/`NEEDS`/`AMB`/`REL`/`LEARN`/`DIARY` |
| E. Autonomy & Goal Planner | `CLIENT` + `EXISTING_SERVER` | Automated-test verified | Local drafts + `.af suggest`; no silent irreversible actions |
| F. Party, Raid & Combat Commander | `EXISTING_SERVER` | Automated-test verified | `@all` orders, readiness, surveys, dungeon checklist |
| G. Adventure, Quests & World | `EXISTING_SERVER` + `BLOCKED` | Partial | Nearby/accept/hunt/dungeon live; world catalog search `BLOCKED` |
| H. Character, Inventory & Economy | `EXISTING_SERVER` + `CLIENT` | Automated-test verified | Gear/bags/craftlist/choices + local shopping list |
| I. AI Operations & Diagnostics | `EXISTING_SERVER` + `CLIENT` | Automated-test verified | Budget/breaker telemetry, capability matrix, measured client metrics |
| J. Integrations & Localization | `CLIENT` | Automated-test verified | Optional detection (`pfUI`/`pfQuest`/`pfQuest-turtle`/`TortoiseBotsManager`), `enUS` |
| K. Living Companion Simulation | `EXISTING_SERVER` + `BLOCKED` | Partial | Online Brain state live; offline owner progression `BLOCKED` |
| L. Adventure Director | `CLIENT` + `EXISTING_SERVER` | Automated-test verified | Bookmarks, dungeon list, hunt controls |
| M. Tactical Coordination | `EXISTING_SERVER` | Automated-test verified | Deterministic server-side orders, surveys, emergency cancel |
| N. Customization & Accessibility | `CLIENT` | Automated-test verified | High contrast, quiet mode, lock/unlock, reset, keybindings |
| O. Recipes & Command Palette | `CLIENT` | Automated-test verified | Allowlisted reminder triggers (no unattended mutations), searchable `.af` palette |
| P. AI Ops Resilience | `CLIENT` | Automated-test verified | Timeout/error/unconfirmed honesty, zero client credentials |
| Q. Privacy & Admin Gating | `CLIENT` + `EXISTING_SERVER` | Automated-test verified | Redacted diagnostics export, dev hints only (server enforces security) |
| R. Compatibility Lab | `CLIENT` | Automated-test verified | Verified external matrix + pure Lua 5.0 validator |
| S. Native Interaction Surfaces | `CLIENT` | Automated-test verified | Minimap button, movable HUD, Escape-safe window |
| T. Map Pins & Session Recorder | `CLIENT` | Automated-test verified | Manual pins + read-only session timeline recorder |
| U. Profiles & Help Center | `CLIENT` | Automated-test verified | `AFN_PROFILE_V1` safe import/export, `/afn` encyclopedia |
| V. Performance & Resilience | `CLIENT` | Automated-test verified | Idle-off scheduler, lazy tab construction, bounded buffers |
| W. Protocol Correctness | `EXISTING_SERVER` | Automated-test verified | `[AF1]` hex chunk reassembly, bounded serial ring, zero mutation replay |

*In-game client runtime smoke test on Turtle WoW 1.18.1 (`7272`): **`NOT RUN`** (manual step: copy ZIP/folder to client `Interface/AddOns/AzerothFriendNext/`).*
