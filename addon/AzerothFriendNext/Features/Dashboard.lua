-- AzerothFriendNext: Features/Dashboard.lua (Feature A & U)
-- Active companion overview, quick commands, freshness, alerts, and first-run status.

local Dashboard = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Companion Dashboard" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local card = AFN.Widgets.CreateCard(panel, 668, 96, 8, -34)
    Dashboard._refs.summary = AFN.Widgets.CreateLabel(card, AFN.Theme.FONT_BODY, "", "TOPLEFT", card, "TOPLEFT", 10, -10, 648)

    local rowY = -140
    local actions = {
        { label = "Claim",   fn = function() AFN.Transport.QuickAction("claim") end,   tip = ".af claim <target/bot>" },
        { label = "Release", fn = function()
            local bot = AFN.Transport.ResolveTargetBot()
            if bot then
                AFN.Widgets.Confirm("Release Companion", "Release '" .. bot .. "'?", function()
                    AFN.Transport.QuickAction("release", bot)
                end)
            else
                AFN.Store.AddNotification("warn", "command", AFN.L("ERR_NO_BOT_SELECTED"))
            end
        end, tip = ".af release <target/bot>" },
        { label = "Follow",  fn = function() AFN.Transport.QuickAction("follow") end,  tip = ".af bot <target/bot> follow" },
        { label = "Stay",    fn = function() AFN.Transport.QuickAction("stay") end,    tip = ".af bot <target/bot> stay" },
        { label = "Attack",  fn = function() AFN.Transport.QuickAction("attack") end,  tip = ".af bot <target/bot> attack" },
        { label = "Sync Brain", fn = function() AFN.Transport.RequestBrain() end,      tip = ".af aimmo brain <target/bot>" },
        { label = "Stop AI", fn = function() AFN.Transport.QuickAction("stop") end,    tip = ".af cancel <target/bot> all" },
        { label = "HUD",     fn = function() AFN.HUD.Toggle() end,                     tip = "Toggle compact movable HUD" },
    }
    local i
    for i = 1, table.getn(actions) do
        local a = actions[i]
        local row = (i <= 4) and 0 or 1
        local col = math.mod(i - 1, 4)
        local b = AFN.Widgets.CreateButton(panel, a.label, 158, 22, a.fn, a.tip)
        b:SetPoint("TOPLEFT", panel, "TOPLEFT", 8 + col * 164, rowY - row * 26)
    end

    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_HEAD, "Recent Action Timeline (Local & Server)", "TOPLEFT", panel, "TOPLEFT", 8, -198)
    Dashboard._refs.actions = AFN.Widgets.CreateTextArea(panel, 330, 218, 8, -218, 13)

    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_HEAD, "Notifications", "TOPLEFT", panel, "TOPLEFT", 346, -198)
    Dashboard._refs.alerts = AFN.Widgets.CreateTextArea(panel, 330, 218, 346, -218, 13)
end

local function Refresh()
    if not Dashboard._refs.summary then return end
    local bot, src = AFN.Transport.ResolveTargetBot()
    local br = AFN.Store.server.brain or {}
    local obs = AFN.Store.observed or {}
    local srcTag = (src == "target") and " (live target)" or ""
    local lines = {
        "Active Companion: " .. AFN.Theme.HEX.GOLD .. AFN.Compat.EscapeSingleLine(bot or "None", 32) .. AFN.Theme.HEX.RESET .. srcTag ..
            "  |  Autonomy: " .. AFN.Theme.HEX.CYAN .. tostring(br.autonomy or "unknown") .. AFN.Theme.HEX.RESET ..
            "  |  Mood: " .. tostring(br.mood or "neutral") ..
            "  |  Conf: " .. tostring(br.conf or "n/a") .. "%",
        "Activity: " .. tostring(br.activity or "idle") .. "  |  Intention: " .. tostring(br.intention or "none"),
        "Observed Zone: " .. tostring(obs.zone or "unknown") ..
            (obs.subZone and obs.subZone ~= "" and (" (" .. obs.subZone .. ")") or "") ..
            "  |  Group: " .. tostring(obs.groupSize or 1) ..
            "  |  Combat: " .. (obs.inCombat and "YES" or "NO"),
        "Data Freshness: " .. tostring(AFN.Store.server.connectionState) .. " (last sync: " .. tostring(AFN.Store.server.lastSyncText) .. ")",
        AFN.Theme.HEX.OK .. "Next Tip: " .. AFN.Store.GetProactiveTip() .. AFN.Theme.HEX.RESET,
    }
    Dashboard._refs.summary:SetText(table.concat(lines, "\n"))

    local actLines = {}
    local al = AFN.Store.notes.actionLog
    local i
    for i = 1, table.getn(al) do
        local e = al[i]
        table.insert(actLines, "[" .. e.ts .. "] " .. AFN.Theme.StatusColorHex(e.status) .. e.status .. AFN.Theme.HEX.RESET .. " " .. e.summary)
    end
    Dashboard._refs.actions:SetLines(actLines)

    local noteLines = {}
    local nl = AFN.Store.notes.notifications
    for i = 1, table.getn(nl) do
        local n = nl[i]
        local suffix = (n.count and n.count > 1) and (" (x" .. tostring(n.count) .. ")") or ""
        table.insert(noteLines, "[" .. n.ts .. "] [" .. n.category .. "] " .. n.message .. suffix)
    end
    Dashboard._refs.alerts:SetLines(noteLines)
end

AFN.Navigation.RegisterTab("dashboard", "Dashboard", { build = Build, refresh = Refresh })
