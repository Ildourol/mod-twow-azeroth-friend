-- AzerothFriendNext: Features/Combat.lua (Feature F, M & Playbook UI)
-- Party/raid role orders, readiness, hazard survey, and safe Playbook runner
-- (visual step preview, dry-run zero traffic, confirmed execution, abort status).

local Combat = { _refs = {}, _playbookName = "dungeon_prep", _lastPlaybookResults = {} }

local function EnsureDefaultPlaybook()
    if not AFN.Playbook then return end
    local cdb = AFN.Persistence.GetChar()
    if not cdb.playbooks[Combat._playbookName] then
        AFN.Playbook.Save(Combat._playbookName, {
            ".af gear <bot>",
            ".af party_ready @all",
            ".af bot <bot> follow",
        })
    end
end

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Party, Raid & Playbook Commander" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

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
                    AFN.Transport.SendDotCommand(b.cmd, "party_cmd", "@all", b.isMut, { priority = "emergency" })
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
        local sb = AFN.Widgets.CreateButton(panel, "Survey: " .. mode, 106, 22, function()
            local bot = AFN.Transport.ResolveTargetBot()
            if bot then
                AFN.Transport.SendDotCommand(".af survey " .. bot .. " " .. mode, "survey_" .. mode, bot, false)
            else
                AFN.Store.AddNotification("warn", "combat", AFN.L("ERR_NO_BOT_SELECTED"))
            end
        end, ".af survey <bot> " .. mode)
        sb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8 + (i - 1) * 112, -68)
    end

    -- Playbook dry-run & confirmed execute buttons
    local btnDry = AFN.Widgets.CreateButton(panel, "Dry-Run PB", 94, 22, function()
        EnsureDefaultPlaybook()
        local bot = AFN.Transport.ResolveTargetBot()
        local ok, err, res = AFN.Playbook.Execute(Combat._playbookName, bot, true)
        Combat._lastPlaybookResults = res or {}
        if not ok then
            AFN.Store.AddNotification("warn", "playbook", "Dry-run blocked: " .. tostring(err))
        else
            AFN.Print("Playbook dry-run complete (0 packets sent).")
        end
        AFN.Navigation.RefreshActive()
    end, "Preview resolved playbook steps without sending traffic")
    btnDry:SetPoint("TOPLEFT", panel, "TOPLEFT", 464, -68)

    local btnRun = AFN.Widgets.CreateButton(panel, "Run PB", 78, 22, function()
        EnsureDefaultPlaybook()
        local bot = AFN.Transport.ResolveTargetBot()
        AFN.Widgets.Confirm("Execute Playbook", "Run playbook '" .. Combat._playbookName .. "' for " .. tostring(bot or "none") .. "?", function()
            local ok, err, res = AFN.Playbook.Execute(Combat._playbookName, bot, false, { confirmed = true })
            Combat._lastPlaybookResults = res or {}
            if not ok then
                AFN.Store.AddNotification("warn", "playbook", "Playbook aborted: " .. tostring(err))
            else
                AFN.Print("Playbook transmitted (unconfirmed until server ACK).")
            end
            AFN.Navigation.RefreshActive()
        end)
    end, "Execute allowlisted playbook after confirmation")
    btnRun:SetPoint("LEFT", btnDry, "RIGHT", 6, 0)

    Combat._refs.info = AFN.Widgets.CreateTextArea(panel, 668, 330, 8, -100, 19)
end

local function Refresh()
    if not Combat._refs.info then return end
    EnsureDefaultPlaybook()
    local obs = AFN.Store.observed
    local lines = {
        "Group Status: " .. (obs.inRaid and "Raid" or (obs.inGroup and "Party" or "Solo")) ..
            " | Size: " .. tostring(obs.groupSize or 1) ..
            " | In Combat: " .. (obs.inCombat and "YES" or "NO"),
        "Target: " .. tostring(obs.targetName or "none") ..
            (obs.targetHpPct and (" (HP " .. tostring(obs.targetHpPct) .. "%)") or ""),
        "",
        AFN.Theme.HEX.CYAN .. "Playbook Preview: " .. Combat._playbookName .. " (dry-run sends 0 traffic)" .. AFN.Theme.HEX.RESET,
    }
    local bot = AFN.Transport.ResolveTargetBot()
    local preview, pErr = AFN.Playbook.Preview(Combat._playbookName, bot)
    local i
    if preview then
        for i = 1, table.getn(preview) do
            table.insert(lines, "  " .. tostring(i) .. ". [" .. preview[i].kind .. "] " .. preview[i].cmd)
        end
    else
        table.insert(lines, "  (select a companion to resolve steps: " .. tostring(pErr) .. ")")
    end
    if table.getn(Combat._lastPlaybookResults) > 0 then
        table.insert(lines, "Last Run Status:")
        for i = 1, table.getn(Combat._lastPlaybookResults) do
            local r = Combat._lastPlaybookResults[i]
            table.insert(lines, "  step " .. tostring(r.step) .. ": " .. tostring(r.status) .. " -> " .. tostring(r.cmd))
        end
    end
    table.insert(lines, "")
    table.insert(lines, "Dungeon Preparation Checklist (Local):")
    local checks = AFN.Persistence.GetChar().checklists.dungeonPrep or {}
    for i = 1, table.getn(checks) do
        local c = checks[i]
        table.insert(lines, (c.done and "[x] " or "[ ] ") .. tostring(c.label))
    end
    Combat._refs.info:SetLines(lines)
end

AFN.Navigation.RegisterTab("combat", "Combat", { build = Build, refresh = Refresh })
