-- AzerothFriendNext: Features/Combat.lua (Feature F & M)
-- Party/raid role orders, readiness, hazard survey, and dungeon controls.

local Combat = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Party, Raid & Tactical Commander" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local btns = {
        { label = "Party Ready", cmd = ".af party_ready @all", isMut = false },
        { label = "All Follow",  cmd = ".af order @all follow", isMut = true },
        { label = "All Stay",    cmd = ".af order @all stay", isMut = true },
        { label = "Cancel All",  cmd = ".af cancel @all all", isMut = true },
        { label = "LFT Status",  cmd = ".af lft status", isMut = false },
        { label = "Dungeon Stat", cmd = ".af dungeon status", isMut = false },
    }
    local i
    for i = 1, table.getn(btns) do
        local b = btns[i]
        local w = AFN.Widgets.CreateButton(panel, b.label, 104, 24, function()
            if b.label == "Cancel All" then
                AFN.Widgets.Confirm("Cancel All Actions", "Cancel all queued/active AI actions for @all?", function()
                    AFN.Transport.SendDotCommand(b.cmd, "party_cmd", "@all", b.isMut)
                end)
            else
                AFN.Transport.SendDotCommand(b.cmd, "party_cmd", "@all", b.isMut)
            end
        end, b.cmd)
        w:SetPoint("TOPLEFT", panel, "TOPLEFT", 8 + (i - 1) * 110, -36)
    end

    local surveyBtns = { "hazards", "pull", "tactical", "loot" }
    for i = 1, table.getn(surveyBtns) do
        local mode = surveyBtns[i]
        local sb = AFN.Widgets.CreateButton(panel, "Survey: " .. mode, 118, 22, function()
            local bot = AFN.Store.GetSelectedBot()
            if bot then
                AFN.Transport.SendDotCommand(".af survey " .. bot .. " " .. mode, "survey_" .. mode, bot, false)
            else
                AFN.Store.AddNotification("warn", "combat", AFN.L("ERR_NO_BOT_SELECTED"))
            end
        end, ".af survey <bot> " .. mode)
        sb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8 + (i - 1) * 124, -68)
    end

    Combat._refs.info = AFN.Widgets.CreateTextArea(panel, 668, 330, 8, -100, 19)
end

local function Refresh()
    if not Combat._refs.info then return end
    local obs = AFN.Store.observed
    local lines = {
        "Group Status: " .. (obs.inRaid and "Raid" or (obs.inGroup and "Party" or "Solo")) ..
            " | Size: " .. tostring(obs.groupSize or 1) ..
            " | In Combat: " .. (obs.inCombat and "YES" or "NO"),
        "Target: " .. tostring(obs.targetName or "none") ..
            (obs.targetHpPct and (" (HP " .. tostring(obs.targetHpPct) .. "%)") or ""),
        "",
        "Dungeon Preparation Checklist (Local):",
    }
    local checks = AFN.Persistence.GetChar().checklists.dungeonPrep or {}
    local i
    for i = 1, table.getn(checks) do
        local c = checks[i]
        table.insert(lines, (c.done and "[x] " or "[ ] ") .. tostring(c.label))
    end
    table.insert(lines, "")
    table.insert(lines, AFN.Theme.HEX.MUTED .. "Combat-critical actions stay deterministic & server-side (never LLM-blocked)." .. AFN.Theme.HEX.RESET)
    Combat._refs.info:SetLines(lines)
end

AFN.Navigation.RegisterTab("combat", "Combat", { build = Build, refresh = Refresh })
