-- AzerothFriendNext: Capabilities.lua
-- Source-grounded capability matrix classified as:
--   CLIENT          - Local UI or observed WoW client game state
--   EXISTING_SERVER - Verified existing server command or AFUI/AF1 contract
--   BLOCKED         - Missing server endpoint/guarantee (honest degraded UX)

local Capabilities = {
    _registry = {},
    _order = {},
}

AFN.Capabilities = Capabilities

function Capabilities.Register(id, info)
    if type(id) ~= "string" or id == "" then
        return
    end
    if not Capabilities._registry[id] then
        table.insert(Capabilities._order, id)
    end
    info = info or {}
    info.id = id
    info.class = info.class or "CLIENT"
    info.permission = info.permission or "SEC_PLAYER"
    info.kind = info.kind or "read"
    Capabilities._registry[id] = info
end

function Capabilities.Get(id)
    return Capabilities._registry[id]
end

function Capabilities.List(filterClass)
    local out = {}
    local i
    for i = 1, table.getn(Capabilities._order) do
        local info = Capabilities._registry[Capabilities._order[i]]
        if info and (not filterClass or filterClass == "all" or info.class == filterClass) then
            table.insert(out, info)
        end
    end
    return out
end

function Capabilities.IsAvailable(id)
    local info = Capabilities._registry[id]
    if not info then
        return false, "unknown_capability"
    end
    if info.class == "BLOCKED" then
        return false, info.reason or "blocked_by_server"
    end
    if info.permission == "SEC_DEVELOPER" and not AFN.Permissions.IsDeveloper() then
        return false, "requires_developer"
    end
    return true, nil
end

-- Seed verified capability entries (from read-only src/ contract audit).
local function SeedDefaults()
    -- Core companion & lifecycle
    Capabilities.Register("roster.list",         { class = "EXISTING_SERVER", command = ".af bots / AFUI LIST", permission = "SEC_PLAYER", kind = "read", desc = "List owned companions and online status." })
    Capabilities.Register("roster.claim",        { class = "EXISTING_SERVER", command = ".af claim <bot>", permission = "SEC_PLAYER", kind = "mutation", desc = "Claim an eligible companion." })
    Capabilities.Register("roster.release",      { class = "EXISTING_SERVER", command = ".af release <bot>", permission = "SEC_PLAYER", kind = "mutation", desc = "Release a claimed companion." })
    Capabilities.Register("bot.quick_actions",   { class = "EXISTING_SERVER", command = ".af bot <bot> <follow|stay|attack|stop|status|strategy>", permission = "SEC_PLAYER", kind = "mutation", desc = "Direct companion control commands." })
    Capabilities.Register("bot.mode",            { class = "EXISTING_SERVER", command = ".af mode <bot> <combat|travel|idle|social|automatic>", permission = "SEC_PLAYER", kind = "mutation", desc = "Switch companion behavior mode." })
    Capabilities.Register("bot.control",         { class = "EXISTING_SERVER", command = ".af control <bot> <automatic|manual>", permission = "SEC_PLAYER", kind = "mutation", desc = "Toggle automatic or manual control." })
    Capabilities.Register("bot.autonomy",        { class = "EXISTING_SERVER", command = ".af autonomy <bot> <on|off|status>", permission = "SEC_PLAYER", kind = "mutation", desc = "Toggle server autonomy loop." })
    Capabilities.Register("bot.autopilot",       { class = "EXISTING_SERVER", command = ".af autopilot <bot> <on|off|auto|status>", permission = "SEC_PLAYER", kind = "mutation", desc = "Toggle autopilot controller." })

    -- Living Brain & AI-MMO bridge
    Capabilities.Register("brain.inspect",       { class = "EXISTING_SERVER", command = ".af aimmo brain <bot>", permission = "SEC_PLAYER", kind = "read", desc = "Fetch BRAIN/PERS/NEEDS/AMB/REL/LEARN telemetry." })
    Capabilities.Register("brain.autonomy_lvl",  { class = "EXISTING_SERVER", command = ".af aimmo autonomy <bot> <0..4>", permission = "SEC_PLAYER", kind = "mutation", desc = "Set adaptive autonomy level 0..4 (emits refreshed BRAIN| telemetry in V8)." })
    Capabilities.Register("brain.relationships", { class = "EXISTING_SERVER", command = ".af aimmo relationship <bot>", permission = "SEC_PLAYER", kind = "read", desc = "Fetch up to 12 peer-isolated REL| entries." })
    Capabilities.Register("aimmo.bot",           { class = "EXISTING_SERVER", command = ".af aimmo bot <bot>", permission = "SEC_PLAYER", kind = "read", desc = "Fetch companion AI-MMO state & drives." })
    Capabilities.Register("aimmo.diary",         { class = "EXISTING_SERVER", command = ".af aimmo diary <bot> [filter]", permission = "SEC_PLAYER", kind = "read", desc = "Fetch companion diary entries." })
    Capabilities.Register("aimmo.tool_validate", { class = "EXISTING_SERVER", command = ".af aimmo tool <bot> <tool> [guid] [note]", permission = "SEC_PLAYER", kind = "read", desc = "Validation-only tool check (no in-game dispatch)." })
    Capabilities.Register("aimmo.admin",         { class = "EXISTING_SERVER", command = ".af aimmo <status|flag|set|mode|submode|gate|reconcile|panic|condense|logs|clearlogs>", permission = "SEC_DEVELOPER", kind = "mutation", desc = "Developer/GM AI-MMO controls." })

    -- Memory, personality & goals
    Capabilities.Register("memory.manage",       { class = "EXISTING_SERVER", command = ".af memory <bot> [clear|<note>]", permission = "SEC_PLAYER", kind = "mutation", desc = "View, add, or clear companion notes." })
    Capabilities.Register("personality.preset",  { class = "EXISTING_SERVER", command = ".af personality <list|<bot> [preset]>", permission = "SEC_PLAYER", kind = "mutation", desc = "List or apply companion personality preset." })
    Capabilities.Register("goals.suggest",       { class = "EXISTING_SERVER", command = ".af suggest <bot> [both|short|long|actions]", permission = "SEC_PLAYER", kind = "read", desc = "Request server goal suggestions." })
    Capabilities.Register("goals.local_draft",   { class = "CLIENT", desc = "Local persistent goal drafts, checklists, and session planning." })

    -- Party, combat & tactical
    Capabilities.Register("party.order",         { class = "EXISTING_SERVER", command = ".af order <@role> <action> [args]", permission = "SEC_PLAYER", kind = "mutation", desc = "Group/role tactical orders." })
    Capabilities.Register("party.run",           { class = "EXISTING_SERVER", command = ".af run <bot|@role> <action> [args]", permission = "SEC_PLAYER", kind = "mutation", desc = "Run cataloged action on bot or role." })
    Capabilities.Register("party.ready",         { class = "EXISTING_SERVER", command = ".af party_ready [@role]", permission = "SEC_PLAYER", kind = "read", desc = "Check party readiness." })
    Capabilities.Register("party.cancel",        { class = "EXISTING_SERVER", command = ".af cancel <bot|@role> [scope]", permission = "SEC_PLAYER", kind = "mutation", desc = "Cancel queued/active AI actions." })
    Capabilities.Register("party.survey",        { class = "EXISTING_SERVER", command = ".af survey <bot> <hazards|pull|tactical|loot>", permission = "SEC_PLAYER", kind = "read", desc = "Run tactical/hazard survey." })
    Capabilities.Register("dungeon.control",     { class = "EXISTING_SERVER", command = ".af dungeon <start|pause|resume|skip|stop|status|list|mode|here>", permission = "SEC_PLAYER", kind = "mutation", desc = "Manage dungeon plans." })
    Capabilities.Register("lft.control",         { class = "EXISTING_SERVER", command = ".af lft <status|join|role|leave>", permission = "SEC_PLAYER", kind = "mutation", desc = "Interact with LFT queue." })

    -- Adventure, quests & character
    Capabilities.Register("quests.manage",       { class = "EXISTING_SERVER", command = ".af quests <bot> [nearby|accept|accept_all|turnin]", permission = "SEC_PLAYER", kind = "mutation", desc = "Discover, accept, or turn in quests." })
    Capabilities.Register("hunt.control",        { class = "EXISTING_SERVER", command = ".af hunt <bot> [start|status|cancel]", permission = "SEC_PLAYER", kind = "mutation", desc = "Bounded grind/hunt loop." })
    Capabilities.Register("inspect.gear",        { class = "EXISTING_SERVER", command = ".af gear <bot> / AFUI GEAR", permission = "SEC_PLAYER", kind = "read", desc = "Inspect equipped gear." })
    Capabilities.Register("inspect.bags",        { class = "EXISTING_SERVER", command = ".af bags <bot> [page] / AFUI BAGS", permission = "SEC_PLAYER", kind = "read", desc = "Inspect bags (paginated)." })
    Capabilities.Register("inspect.craft",       { class = "EXISTING_SERVER", command = ".af craftlist <bot> / AFUI CRAFT", permission = "SEC_PLAYER", kind = "read", desc = "Inspect crafting list." })
    Capabilities.Register("inspect.choices",     { class = "EXISTING_SERVER", command = ".af choices <bot> / AFUI CHOICES", permission = "SEC_PLAYER", kind = "read", desc = "Inspect available choices." })
    Capabilities.Register("inspect.catalog",     { class = "EXISTING_SERVER", command = ".af catalog [cat|action]", permission = "SEC_PLAYER", kind = "read", desc = "Browse action catalog." })

    -- Client-native features
    Capabilities.Register("client.hud",          { class = "CLIENT", desc = "Movable compact companion HUD and minimap launcher." })
    Capabilities.Register("client.dialogue",     { class = "CLIENT", desc = "Bounded local dialogue log, drafts, and chat mirroring." })
    Capabilities.Register("client.map_pins",     { class = "CLIENT", desc = "Manual map pins, waypoints, and bookmarks." })
    Capabilities.Register("client.recipes",      { class = "CLIENT", desc = "Declarative reminder routines (confirmation required for mutations)." })
    Capabilities.Register("client.recorder",     { class = "CLIENT", desc = "Read-only session timeline recorder and summary export." })
    Capabilities.Register("client.profiles",     { class = "CLIENT", desc = "Account/char layout presets with safe key=value import/export." })
    Capabilities.Register("client.diagnostics",  { class = "CLIENT", desc = "Measured client memory, event counters, latency, and redacted export." })
    Capabilities.Register("client.palette",      { class = "CLIENT", desc = "Searchable command palette with previews and recents." })

    -- Blocked / missing server capabilities (honestly documented)
    Capabilities.Register("server.correlation_ids", { class = "BLOCKED", reason = "Server does not emit per-request correlation IDs on .af or AFUI commands." })
    Capabilities.Register("server.autonomy_ack",    { class = "BLOCKED", reason = ".af aimmo autonomy returns SysMsg only; no structured BRAIN| ACK is re-emitted." })
    Capabilities.Register("server.tool_dispatch",   { class = "BLOCKED", reason = ".af aimmo tool is [VALIDATION_ONLY] on server; no in-game action is dispatched." })
    Capabilities.Register("server.world_search",    { class = "BLOCKED", reason = "No paginated NPC/item/quest world-catalog search endpoint exists on server." })
    Capabilities.Register("server.offline_prog",    { class = "BLOCKED", reason = "Offline owner progression requires server core lifecycle support (read-only boundary)." })
    Capabilities.Register("server.voice_direct",    { class = "BLOCKED", reason = "Client has no native STT/TTS engine; optional external voice module not required." })
    Capabilities.Register("server.raw_passthrough", { class = "BLOCKED", reason = "Arbitrary raw command passthrough disabled by server config (AllowRawPassthrough = 0)." })
end

SeedDefaults()
