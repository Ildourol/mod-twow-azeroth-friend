-- AzerothFriendNext: Features/Operations.lua (Feature I & P)
-- Live AI-MMO bot settings, feature flags, modes, budget/breaker telemetry,
-- and capability matrix.

local Ops = { _refs = {}, _autoSyncAt = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "AI Ops, Bot Settings & Flags" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local btnSync = AFN.Widgets.CreateButton(panel, "Sync Bot AI-MMO", 128, 24, function()
        local bot = AFN.Transport.ResolveTargetBot()
        if bot then
            AFN.Transport.SendDotCommand(".af aimmo bot " .. bot, "aimmo_bot", bot, false)
        else
            AFN.Store.AddNotification("warn", "ops", AFN.L("ERR_NO_BOT_SELECTED"))
        end
    end, ".af aimmo bot <target/bot>")
    btnSync:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)

    local btnBrain = AFN.Widgets.CreateButton(panel, "Sync Brain", 96, 24, function()
        AFN.Transport.RequestBrain()
    end, ".af aimmo brain <target/bot>")
    btnBrain:SetPoint("LEFT", btnSync, "RIGHT", 6, 0)

    Ops._refs.status = AFN.Widgets.CreateTextArea(panel, 668, 178, 8, -68, 11)
    Ops._refs.caps = AFN.Widgets.CreateTextArea(panel, 668, 182, 8, -254, 11)
end

local function FormatKvLine(prefix, tbl, maxItems)
    if type(tbl) ~= "table" then
        return prefix .. "(not synced)"
    end
    local keys = {}
    local k
    for k in pairs(tbl) do
        table.insert(keys, k)
    end
    if table.getn(keys) == 0 then
        return prefix .. "(not synced)"
    end
    table.sort(keys)
    local out = {}
    local limit = maxItems or 12
    local i
    for i = 1, table.getn(keys) do
        if i > limit then break end
        table.insert(out, tostring(keys[i]) .. "=" .. tostring(tbl[keys[i]]))
    end
    return prefix .. table.concat(out, " | ")
end

local function Refresh()
    if not Ops._refs.status then return end
    local srv = AFN.Store.server
    local bg = srv.budget or {}
    local bot = AFN.Transport.ResolveTargetBot()
    local now = AFN.Compat.Now()
    if bot and (not srv.options or not next(srv.options)) and (now == 0 or (now - (Ops._autoSyncAt[bot] or 0)) >= 20) then
        Ops._autoSyncAt[bot] = now
        AFN.Transport.SendDotCommand(".af aimmo bot " .. bot, "aimmo_bot", bot, false)
    end

    local lines = {
        AFN.Theme.HEX.CYAN .. "Budget & Provider Telemetry - " .. tostring(bot or "none") .. AFN.Theme.HEX.RESET,
        "Day: " .. tostring(bg.day or "n/a") ..
            " | Spent: " .. tostring(bg.spent or "n/a") ..
            " | Limit: " .. tostring(bg.limit or "n/a") ..
            " | Paused: " .. tostring(bg.paused or "unknown") ..
            " | Latency: " .. (AFN.Diagnostics.lastLatencyMs and (tostring(AFN.Diagnostics.lastLatencyMs) .. "ms") or "n/a"),
        "Breaker Open: " .. tostring(bg.breaker_open or "unknown") ..
            " | HTTP Err: " .. tostring(bg.http_err or "0") ..
            " | Last Status: " .. tostring(bg.last_status or "n/a"),
        FormatKvLine("Modes: ", srv.modes, 8),
        FormatKvLine("Mind:  ", srv.mind, 8),
        FormatKvLine("Cfg:   ", srv.options, 8),
        FormatKvLine("Flags: ", srv.flags, 10),
        FormatKvLine("Drives:", srv.drives, 8),
    }
    Ops._refs.status:SetLines(lines)

    local capLines = { AFN.Theme.HEX.GOLD .. "Capability Matrix (CLIENT / EXISTING_SERVER / BLOCKED)" .. AFN.Theme.HEX.RESET }
    local caps = AFN.Capabilities.List("all")
    local i
    for i = 1, table.getn(caps) do
        local c = caps[i]
        table.insert(capLines, "[" .. c.class .. "] " .. c.id .. " - " .. tostring(c.desc or c.reason or ""))
    end
    Ops._refs.caps:SetLines(capLines)
end

AFN.Navigation.RegisterTab("operations", "AI Ops", { build = Build, refresh = Refresh })
