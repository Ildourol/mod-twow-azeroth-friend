# Azeroth Friend

![Azeroth Friend](readme-cover.png)

**Azeroth Friend** is a companion AI module and WoW 1.12.1 HUD (`AzerothFriendUI`) for Turtle WoW (`tortoise-wow` with statically linked `TortoiseBots`). It gives your owned companions unified memory across conversations, owner commands, and autonomous AI thinking, along with close-range NPC/vendor/quest interactions and a translucent dark-slate in-game interface.

## Key Features

- **Unified Companion Memory & Activity Log**: Replaces separate goal/purpose tracking with one rolling memory and activity log summary fed continuously by **talks** (chat/overhearing), **owner commands**, and **autonomous AI thoughts & actions**—and feeds that summary directly back into the planner's **Thoughts**.
- **Single Automation Switch**: Toggle cleanly between **Full Automation** (defense, recovery, staying near you, and autonomous player-like behavior) and **Manual Control** from the addon or `.azerothfriend` commands.
- **Close-Range (`1–3` Yard) NPC, Vendor & Quest Interactions**: Automatically approaches NPCs to `1–3` yards without double-offset drift, executes talk/gossip/vendor/repair/quest accept & turn-in actions, and holds in close NPC range (`AzerothFriend.NpcInteract.HoldSeconds`) so follow/leash logic does not pull the companion away mid-interaction.
- **Natural Chat & Direct Commands**: Address companions directly in chat (e.g., `Saelius, talk to target`, `Saelius, accept quest`, `Saelius, attack my target`, `Saelius, grind`, `Saelius, trade with me`, `Saelius, follow`, `Saelius, stay`) or use `.azerothfriend` / `/af` commands.
- **Translucent `AzerothFriendUI` Addon**: Dark-slate translucent HUD with an expandable left companion roster (`>>` / `<<`), **Thoughts & Memory**, **Actions**, **Commands**, **Inspector**, **Settings**, and **Companion Memory & Log** panels.
- **Diagnostics & Debug Tracking**: Built-in diagnostic ring buffer, optional `logs/azeroth_friend_debug.log` output when `AzerothFriend.Debug = 1`, and `.af debug [errors|clear|on|off|status]`.

## Installation

1. **Module Source**: Place this repository at `modules/mod-twow-azeroth-friend` inside your `tortoise-wow` source tree and configure your Release x64 build with `-DMODULES=static` (and static `TortoiseBots`).
2. **Configuration**: Copy [conf/mod-twow-azeroth-friend.conf.dist](conf/mod-twow-azeroth-friend.conf.dist) to `server/etc/modules/mod-twow-azeroth-friend.conf` (UTF-8 without BOM) and review `AzerothFriend.Enable`, `AzerothFriend.BotControl.Enable`, `AzerothFriend.Debug`, and `AzerothFriend.NpcInteract.*`.
3. **Database SQL**: Back up your Characters database, then apply **all** SQL files in [data/sql/character](data/sql/character) in filename order:
   - `00000000_azeroth_friend_tables.sql`
   - `2026_12_05_azeroth_friend_automatic_mode.sql`
   - `2026_12_29_azeroth_friend_aimmo_bridge.sql`
   - Plus all other migration files in `data/sql/character/` in filename order (including older migrations when upgrading an existing database).
4. **Client Addon**: Copy `addon/AzerothFriendUI` into your WoW 1.12.1 client's `Interface/AddOns/` folder.

## Commands

### In-Game Addon & Slash Commands
- `/af`, `/azerothfriend`, `/friend` — Open/toggle the `AzerothFriendUI` companion window and run subcommands.
- `/afm`, `/afmonitor`, `/oapm`, `/om` — Toggle the companion monitor HUD.
- `/afi` or `/afinspect` — Open the Companion Inspector (`gear`, `bags`, `diag`).
- `/af feedback <note>` / `/af feedback log` — Save or view local HUD notes.
- `/af attack [name]`, `/af interrupt`, `/af stopcombat` — Order the selected companion to engage, interrupt, or disengage. With no name, `attack` uses your in-game target.
- `/af follow [member]` — Follow you or the named group member. `/af talk [NPC]` approaches and interacts with the selected or named friendly NPC. Use `/af trainer` to learn available skills.
- `/af accept selected` accepts a single quest from the selected giver. `/af accept <id|title>` asks for a specific quest. Use `/af accept all` to take all eligible offers.
- `/af turnin <quest ID> [reward slot]` hands in a completed quest. Reward slots start at 1. Quests with several rewards require an explicit slot.
- `/af hazards` lists native hazards tracked by the selected companion and nearby hostile ground spells. `/af pullpreview` estimates the size of a pull against your selected enemy, including the approach route, creature packs, and assist chains. It does not initiate combat.
- `/af lft status` reports your native dungeon queue. Use `/af lft join <roles> <code[:code...]>` with role letters `t` (tank), `h` (healer), and `d` (damage). During the native role check, `/af lft role me <roles>` answers for you and `/af lft role <companion> <roles>` answers for an owned companion in a dungeon party you lead. Use `/af lft accept` to accept your proposal, `/af lft leave` to cancel, and `/af lft listings [id]` to request listings in the native finder. The native finder validates dungeon codes and roles and handles proposals and group formation.
- `/af dungeon list` and `/af dungeon here` discover native plans. `/af dungeon start` accepts native `.bot run start` arguments, including a plan, start or stop points, and player-led mode. Use `/af dungeon status`, `pause`, `resume`, `skip`, or `stop` to manage the run. TortoiseBots applies its existing commander permissions, plan data, and `AiPlayerbot.DungeonSelfClear` setting. Azeroth Friend waits for the run to end before resuming autonomous plans for those companions.
- `/af lootlog [before]` shows recent companion acquisitions and group roll offers and outcomes sent to you. The report gives the cursor for older entries. It keeps recent events in memory until server restart.

Select the companion in the roster before targeting an NPC or enemy. Overview shows the latest server order response, active cast, life state, and combo points. An accepted order was dispatched or started. A deferred NPC order reports arrival, failure, or interruption separately.

### Server / GM Commands (`.azerothfriend` / `.af`)
- `.af bots` / `.af status` — List owned companions and planner status.
- `.af autonomy <bot> on|off` — Enable or pause per-bot autonomy.
- `.af mode <bot> <automatic|combat|travel|idle|social>` — Set companion posture/mode.
- `.af memory <bot> [clear|<note>]` — View, clear, or add a note to the companion's unified memory & log summary.
- `.af debug [errors|clear|on|off|status]` — Inspect recent errors/plan failures or toggle debug logging live.
- `.af run <bot|@role> <action> [args]` — Dispatch validated owner-authorized actions (`follow`, `stay`, `attack`, `talk_to`, `accept_quest`, `turn_in_quest`, `repair_errand`, `sell_junk_preview`, `sell_junk`, `fish_start`, `fish_status`, `fish_cancel`, `gather_start`, `gather_status`, `gather_cancel`, `loot_sweep`, `grind`, `engage`, `cc_mark`, `spread`, `spread_reset`, `class_choice`, `blessing_assign`, `totem_preset`, `dungeon_step`, `raid_tactic`, etc.).
- `.af hunt <bot> [start|status|cancel]` — Manage bounded hunting sessions.
- `.af party_ready [@all|@tank|@heal|@dps|@melee|@ranged]` — Check party readiness and block reasons.
- `.af survey <bot> <hazards|pull|tactical|loot [before]>` — Show the selected report. `.af quests <bot> turnin <quest ID> [reward slot]` hands in a completed quest.
- `.af cancel <bot|@role> [all|queue|plan|fishing|errands|hunt]` — Cancel active module work.

## AI-MMO Best-of-Both-Worlds Additions (First Final Release)

This release adds an opt-in, additive AI-MMO bridge layer designed to combine Azeroth Friend's native C++ companion control with structured LLM decision-making, safety guards, and economic tracking:

- **Additive C++17 Bridge (`AzerothFriendAiMmoBridge`)**: Connects the native module runtime to the extended decision, guard, and telemetry pipeline without replacing existing native planning.
- **Python Bridge Modules (`tools/`)**:
  - `friend_budget.py` — Token/request budget tracking and enforcement.
  - `friend_circuit_breaker.py` — Failure-threshold circuit breaker for upstream LLM/RPC calls.
  - `friend_decision_schema.py` — Structured validation schema for AI decision payloads.
  - `friend_local_drive.py` — Local/offline driving fallback logic when external AI is unavailable or tripped.
  - `friend_chat_guard.py` — Input/output chat safety and formatting guardrails.
  - `friend_market_ewma.py` — Exponentially weighted moving average (EWMA) market/price tracking.
  - `friend_decide_router.py` — Routing layer coordinating decision requests across local and external backends.
- **`/v3/decide` RPC Endpoint**: Structured decision RPC endpoint exposed by the bridge for validated, schema-checked companion actions.
- **Audience-Isolated Whisper Memory**: Keeps private whisper conversation context isolated by audience so confidential exchanges do not leak into shared/public memory summaries.
- **SQL Migration & Tables**: Schema additions shipped in `data/sql/character/2026_12_29_azeroth_friend_aimmo_bridge.sql` (applied in filename order with all other `data/sql/character/` files). The 6 tables in that migration are currently **schema-only / reserved** (drives, receipts, diary, market EWMA, activity hourly, and daily budget are not yet persisted to MariaDB; `friend_budget.py` uses optional JSON file persistence).

## Execution Backend Modes (`native` / `python` / `hybrid` / `local`)

Global execution mode defaults to **`native`** (`AzerothFriend.RuntimeMode = "native"` — **zero Python required**). Switch live in-game via `.af aimmo mode <native|python|hybrid|local>` or the **Exec Mode** buttons on the **Options & Budget** tab in `AzerothFriendAiMmo`.

| Mode | Description |
| --- | --- |
| `native` *(default)* | In-process C++ runtime and native API planning (**zero Python needed**). |
| `python` | Delegates supported subsystems to the optional Python bridge (`tools/`). |
| `hybrid` | Combines native C++ fast paths with Python sidecar services where configured. |
| `local` | Local `$0` heuristic/offline mode without paid external LLM calls. |

| Config Key | Default | Subsystem |
| --- | --- | --- |
| `AzerothFriend.RuntimeMode` | `"native"` | Global execution backend mode (fallback for all subsystems). |
| `AzerothFriend.Mode.Planning` | inherits global | Companion planning backend |
| `AzerothFriend.Mode.Decide` | inherits global | AI-MMO decision router backend |
| `AzerothFriend.Mode.Budget` | inherits global | Spend budget tracking & enforcement |
| `AzerothFriend.Mode.Breaker` | inherits global | Upstream failure circuit breaker |
| `AzerothFriend.Mode.Chat` | inherits global | Chat guard & response policy |
| `AzerothFriend.Mode.Market` | inherits global | EWMA market pricing feedback |
| `AzerothFriend.Mode.Drives` | inherits global | Bot drive arbitration engine |
| `AzerothFriend.Mode.World` | inherits global | World/BG/raid scaling & caps |
| `AzerothFriend.Mode.Logs` | inherits global | AI-MMO telemetry & log pipeline |
| `AzerothFriend.Mode.Privacy` | inherits global | Whisper audience isolation & privacy |

## v1.5.0 Mind & Efficiency Upgrades

- **Grounded Prompts**: Feeds current drives, recent receipts, and relevant memories directly into planner prompts.
- **Distilled Insights**: Compresses recurring companion experiences into compact, reusable insights.
- **Goal Hierarchy**: Organizes companion intent across layered goals for steadier long-horizon behavior.
- **Event-Driven Replanning**: Skips redundant LLM replans when no meaningful new event has occurred (`event_driven_replan`, default ON).
- **Zero-Token Fast Paths**: Resolves routine actions locally at zero token cost (`zero_token_fast_paths`, default ON).
- **Prompt Prefix Caching**: Reuses stable prompt prefixes to cut repeated input tokens (`prompt_prefix_caching`, default ON).
- **Priority Lanes**: Separates urgent interactions from background autonomy work to keep responses snappy.
- **Two-Tier Models**: Routes simpler decisions to a lighter model while reserving stronger models for complex calls (`two_tier_models`, default ON).
- **Python DB-Release-Before-HTTP**: Releases database connections before outbound HTTP calls in the optional Python bridge to avoid holding locks during latency.

## v1.6.0 Safety, Voice Hook & Companion Journal

- **Voice Bridge Hook (`voice_bridge`, default OFF)**: Opt-in feature toggle to forward companion events to a voice bridge integration without enabling voice hooks by default.
- **`PAUSE PAID LLM` Panic Button & Quotas**: Prominent panic button on the **Options & Budget** tab in `/afai` dispatching `.af aimmo panic on` / `.af aimmo panic off` (synced from `llm_paused=1|0` in `MIND|...` / `BUDGET|...`), paired with per-bot/player hourly quota enforcement.
- **Companion Diary & Automatic Memory Condensation**: Adds `companion_diary` (default ON) and `memory_condensation` (default ON) toggles plus the 6th **Journal** (`diary`) tab in `/afai` with filter pills (`All | Dungeon | Boss | Wipe | Quest | Social | Condensed`), **Condense Now** (`.af aimmo condense <bot>`), **Refresh** (`.af aimmo diary <bot>`), and mood/type/importance journal entries.

## v1.7.0 Validated Tool-Call Actions

Adds a closed-allowlist `ToolCallValidator` gated by `tool_calls` (`AzerothFriend.AiMmo.ToolCalls.Enable = 1`, `AzerothFriend.AiMmo.ToolCalls.CooldownSeconds = 30`) and `.af aimmo tool <botName> <toolName> [targetGuid] [note]` (currently **validation-only** — it does not execute in-game actions), with `tools_ok` / `tools_rej` counters surfaced in `MIND|...` and on the **Drives & Rollup** tab in `/afai`:

- **Allowed Tools (8):** `invite_to_party`, `buff_player`, `challenge_duel`, `offer_trade`, `share_quest`, `hearth_to_inn`, `set_camp`, `send_mail_thank_you`.
- **Safety Rules:**
  - **Closed allowlist:** Unknown tool names are rejected (`tool_not_allowed`).
  - **Valid bot required:** `botGuid == 0` is rejected (`invalid_bot_guid`).
  - **Combat restriction:** `hearth_to_inn`, `set_camp`, `offer_trade`, and `challenge_duel` are rejected while in combat (`disallowed_in_combat`).
  - **Per-bot, per-tool cooldown:** Enforced via `CooldownSeconds` (default `30`s); repeat calls inside the window are rejected (`cooldown_active`).
  - **Note sanitization:** Free-text notes are sanitized and capped at `140` characters.
  - **Feature-flag gate:** Disabling `tool_calls` rejects tool invocations in `.af aimmo tool` (`tool_calls_disabled`).

## Optional Python Bridge (`tools/`)

Native C++ planning is enabled by default and requires no Python process. For external LLM planning, memory condensation, or tactics plugins, configure the loopback LiveState listener in `mod-twow-azeroth-friend.conf` and run:

```bash
python tools/azeroth_friend_bridge.py --help
```

## Living AI Companions

See [docs/LIVING_AI_COMPANIONS.md](docs/LIVING_AI_COMPANIONS.md) for the standalone cognitive extension layered directly on top of `AiMmoBridgeRuntime` (`src/AzerothFriendLivingBrain.{h,cpp}`, `tools/friend_living_brain.py`, 9th `Brain` Inspector addon tab, and `.af aimmo brain|autonomy|relationship` commands).

## Database Setup (VMaNGOS)

With `Database.AutoUpdate.Enabled = 1` in `mangosd.conf`, VMaNGOS core (`Master.cpp`) **does** auto-import this module's `data/sql/character/` SQL files in filename order via the `module_migrations` ledger. Manual import into your `characters` database remains supported as an alternative before starting `mangosd`.

> **Note:** The 6 tables in `2026_12_29_azeroth_friend_aimmo_bridge.sql` and 5 tables in `2026_12_31_azeroth_friend_living_brain.sql` are currently **schema-only / reserved** and are not yet persisted to MariaDB (`friend_budget.py` and `friend_living_brain.py` support optional atomic JSON file persistence instead).

## License

This module is licensed under the **GNU General Public License v2 or later (`GPL-2.0-or-later`)**, matching `Ildourol/core`. See [LICENSE](LICENSE) for the full text.

Repository owner: `Ildourol` (`https://github.com/Ildourol/mod-twow-azeroth-friend`). Existing commit author recorded in git history: `AGY4 <agy4@local>`.
