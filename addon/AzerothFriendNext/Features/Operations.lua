-- AzerothFriendNext: Features/Operations.lua (Feature I & P)
-- Read-only AI operations view, budget/breaker status, and capability browser.

local Ops = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "AI Operations & Capabilities" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local btnSync = AFN.Widgets.CreateButton(panel, "Sync Bot AI-MMO", 128, 24, function()
        local bot = AFN.Store.GetSelectedBot()
        if bot then
            AFN.Transport.SendDotCommand(".af aimmo bot " .. bot, "aimmo_bot", bot, false)
        else
            AFN.Store.AddNotification("warn", "ops", AFN.L("ERR_NO_BOT_SELECTED"))
        end
    end, ".af aimmo bot <bot>")
    btnSync:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)

    Ops._refs.status = AFN.Widgets.CreateTextArea(panel, 668, 120, 8, -68, 7)
    Ops._refs.caps = AFN.Widgets.CreateTextArea(panel, 668, 232, 8, -196, 13)
end

local function Refresh()
    if not Ops._refs.status then return end
    local bg = AFN.Store.server.budget or {}
    local lines = {
        AFN.Theme.HEX.CYAN .. "Budget & Provider Telemetry (Measured by Server)" .. AFN.Theme.HEX.RESET,
        "Day: " .. tostring(bg.day or "unavailable") ..
            " | Spent: " .. tostring(bg.spent or "unavailable") ..
            " | Limit: " .. tostring(bg.limit or "unavailable") ..
            " | Paused: " .. tostring(bg.paused or "unknown"),
        "Circuit Breaker Open: " .. tostring(bg.breaker_open or "unknown") ..
            " | HTTP Errors: " .. tostring(bg.http_err or "0") ..
            " | Last Status: " .. tostring(bg.last_status or "n/a"),
        "Client Measured Latency: " .. (AFN.Diagnostics.lastLatencyMs and (tostring(AFN.Diagnostics.lastLatencyMs) .. " ms") or "unavailable"),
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
