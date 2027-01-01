-- AzerothFriendNext: CommandPalette.lua
-- Searchable encyclopedia of verified existing .af server commands.

local CommandPalette = {
    COMMANDS = {
        { cmd = ".af guide", cat = "Help", perm = "SEC_PLAYER", kind = "read", desc = "Display server command guide." },
        { cmd = ".af bots", cat = "Roster", perm = "SEC_PLAYER", kind = "read", desc = "List owned companions." },
        { cmd = ".af claim <bot>", cat = "Roster", perm = "SEC_PLAYER", kind = "mutation", desc = "Claim an eligible companion." },
        { cmd = ".af release <bot>", cat = "Roster", perm = "SEC_PLAYER", kind = "mutation", desc = "Release a claimed companion." },
        { cmd = ".af bot <bot> follow", cat = "Quick", perm = "SEC_PLAYER", kind = "mutation", desc = "Order companion to follow." },
        { cmd = ".af bot <bot> stay", cat = "Quick", perm = "SEC_PLAYER", kind = "mutation", desc = "Order companion to stay." },
        { cmd = ".af bot <bot> attack", cat = "Quick", perm = "SEC_PLAYER", kind = "mutation", desc = "Order companion to attack target." },
        { cmd = ".af bot <bot> stop", cat = "Quick", perm = "SEC_PLAYER", kind = "mutation", desc = "Stop companion current action." },
        { cmd = ".af bot <bot> status", cat = "Quick", perm = "SEC_PLAYER", kind = "read", desc = "Show companion status." },
        { cmd = ".af mode <bot> <combat|travel|idle|social|automatic>", cat = "Control", perm = "SEC_PLAYER", kind = "mutation", desc = "Set companion mode." },
        { cmd = ".af control <bot> <automatic|manual>", cat = "Control", perm = "SEC_PLAYER", kind = "mutation", desc = "Set automatic or manual control." },
        { cmd = ".af autonomy <bot> <on|off|status>", cat = "Control", perm = "SEC_PLAYER", kind = "mutation", desc = "Toggle autonomy loop." },
        { cmd = ".af autopilot <bot> <on|off|auto|status>", cat = "Control", perm = "SEC_PLAYER", kind = "mutation", desc = "Toggle autopilot." },
        { cmd = ".af aimmo brain <bot>", cat = "Brain", perm = "SEC_PLAYER", kind = "read", desc = "Sync Brain Inspector telemetry." },
        { cmd = ".af aimmo autonomy <bot> <0..4>", cat = "Brain", perm = "SEC_PLAYER", kind = "mutation", desc = "Set Living Brain autonomy level (0..4)." },
        { cmd = ".af aimmo relationship <bot>", cat = "Brain", perm = "SEC_PLAYER", kind = "read", desc = "Sync companion relationships (REL|)." },
        { cmd = ".af aimmo bot <bot>", cat = "Brain", perm = "SEC_PLAYER", kind = "read", desc = "Sync AI-MMO bot state & drives." },
        { cmd = ".af aimmo diary <bot> [filter]", cat = "Brain", perm = "SEC_PLAYER", kind = "read", desc = "Sync companion diary entries." },
        { cmd = ".af aimmo tool <bot> <tool> [guid] [note]", cat = "Brain", perm = "SEC_PLAYER", kind = "read", desc = "Validation-only tool check." },
        { cmd = ".af memory <bot> [clear|<note>]", cat = "Memory", perm = "SEC_PLAYER", kind = "mutation", desc = "Read, add, or clear memory note." },
        { cmd = ".af personality <list|<bot> [preset]>", cat = "Brain", perm = "SEC_PLAYER", kind = "mutation", desc = "List or set personality preset." },
        { cmd = ".af suggest <bot> [both|short|long|actions]", cat = "Goals", perm = "SEC_PLAYER", kind = "read", desc = "Request goal suggestions." },
        { cmd = ".af inspect <bot>", cat = "Inspect", perm = "SEC_PLAYER", kind = "read", desc = "Inspect companion state." },
        { cmd = ".af gear <bot>", cat = "Character", perm = "SEC_PLAYER", kind = "read", desc = "Inspect companion equipped gear." },
        { cmd = ".af bags <bot> [page]", cat = "Character", perm = "SEC_PLAYER", kind = "read", desc = "Inspect companion bags." },
        { cmd = ".af craftlist <bot>", cat = "Character", perm = "SEC_PLAYER", kind = "read", desc = "Inspect companion crafting list." },
        { cmd = ".af choices <bot>", cat = "Character", perm = "SEC_PLAYER", kind = "read", desc = "Inspect companion choices." },
        { cmd = ".af catalog [category|action]", cat = "Help", perm = "SEC_PLAYER", kind = "read", desc = "Browse action catalog." },
        { cmd = ".af order <@all|@tank|@heal|@dps|@melee|@ranged> <action>", cat = "Party", perm = "SEC_PLAYER", kind = "mutation", desc = "Issue role/party order." },
        { cmd = ".af party_ready [@all|@tank|@heal|@dps]", cat = "Party", perm = "SEC_PLAYER", kind = "read", desc = "Check party readiness." },
        { cmd = ".af cancel <bot|@role> [all|queue|plan|fishing|errands|hunt]", cat = "Party", perm = "SEC_PLAYER", kind = "mutation", desc = "Cancel active/queued work." },
        { cmd = ".af survey <bot> <hazards|pull|tactical|loot>", cat = "Combat", perm = "SEC_PLAYER", kind = "read", desc = "Run tactical/hazard survey." },
        { cmd = ".af quests <bot> [nearby|accept|accept_all|turnin]", cat = "Adventure", perm = "SEC_PLAYER", kind = "mutation", desc = "Manage companion quests." },
        { cmd = ".af hunt <bot> [start|status|cancel]", cat = "Adventure", perm = "SEC_PLAYER", kind = "mutation", desc = "Bounded grind/hunt loop." },
        { cmd = ".af dungeon <start|pause|resume|skip|stop|status|list|mode|here>", cat = "Dungeon", perm = "SEC_PLAYER", kind = "mutation", desc = "Manage dungeon plans." },
        { cmd = ".af lft <status|join|role|leave>", cat = "Party", perm = "SEC_PLAYER", kind = "mutation", desc = "Manage LFT queue." },
        { cmd = ".af status", cat = "Admin", perm = "SEC_DEVELOPER", kind = "read", desc = "Server module status (dev/GM)." },
        { cmd = ".af diag", cat = "Admin", perm = "SEC_DEVELOPER", kind = "read", desc = "Diagnostics summary (dev/GM)." },
        { cmd = ".af aimmo panic <on|off>", cat = "Admin", perm = "SEC_DEVELOPER", kind = "mutation", desc = "Toggle paid LLM panic switch (dev/GM)." },
    },
}

AFN.CommandPalette = CommandPalette

function CommandPalette.Search(query, includeAdmin)
    local out = {}
    local i
    for i = 1, table.getn(CommandPalette.COMMANDS) do
        local c = CommandPalette.COMMANDS[i]
        local allowed = (c.perm ~= "SEC_DEVELOPER") or includeAdmin
        if allowed then
            if AFN.Compat.ContainsCI(c.cmd, query) or
               AFN.Compat.ContainsCI(c.cat, query) or
               AFN.Compat.ContainsCI(c.desc, query) then
                table.insert(out, c)
            end
        end
    end
    return out
end

function CommandPalette.ResolveCommand(template, botName)
    local bot = AFN.Compat.Trim(tostring(botName or AFN.Store.GetSelectedBot() or ""))
    if string.find(template, "<bot>", 1, true) then
        local safe = (AFN.Transport and AFN.Transport.SanitizeBotName) and AFN.Transport.SanitizeBotName(bot, false) or nil
        if not safe then
            if bot == "" then
                return nil, AFN.L("ERR_NO_BOT_SELECTED")
            end
            return nil, "invalid_bot_name"
        end
        bot = safe
    end
    local safeBot = string.gsub(bot, "%%", "%%%%")
    local resolved = string.gsub(template, "<bot>", safeBot)
    return resolved, nil
end
