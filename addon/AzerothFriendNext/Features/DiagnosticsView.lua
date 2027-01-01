-- AzerothFriendNext: Features/DiagnosticsView.lua (Feature V & W)
-- Measured client diagnostics, optional integration status, and session recorder.

local DiagView = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Diagnostics & Session Recorder" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local b1 = AFN.Widgets.CreateButton(panel, "Refresh Metrics", 118, 22, function() Refresh() end)
    b1:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)
    local b2 = AFN.Widgets.CreateButton(panel, "Clear Errors", 96, 22, function() AFN.Diagnostics.ClearErrors(); Refresh() end)
    b2:SetPoint("LEFT", b1, "RIGHT", 6, 0)
    local b3 = AFN.Widgets.CreateButton(panel, "Clear Session", 104, 22, function() AFN.SessionRecorder.Clear(); Refresh() end)
    b3:SetPoint("LEFT", b2, "RIGHT", 6, 0)
    local b4 = AFN.Widgets.CreateButton(panel, "Scan Addons", 96, 22, function() AFN.Integrations.Scan(); Refresh() end)
    b4:SetPoint("LEFT", b3, "RIGHT", 6, 0)

    DiagView._refs.body = AFN.Widgets.CreateTextArea(panel, 668, 356, 8, -72, 21)
end

function Refresh()
    if not DiagView._refs.body then return end
    local summary = AFN.Compat.SplitLines(AFN.Diagnostics.ExportRedactedSummary())
    table.insert(summary, "")
    table.insert(summary, AFN.Theme.HEX.CYAN .. "Optional Integrations Detected" .. AFN.Theme.HEX.RESET)
    local ints = AFN.Integrations.GetStatus()
    local k, v
    for k, v in pairs(ints) do
        table.insert(summary, "- " .. k .. ": " .. (v.loaded and "LOADED" or "not loaded"))
    end
    table.insert(summary, "")
    table.insert(summary, AFN.Theme.HEX.GOLD .. "Recent Session Events (Read-Only)" .. AFN.Theme.HEX.RESET)
    local events = AFN.SessionRecorder.GetEntries("all")
    local i
    for i = 1, table.getn(events) do
        local e = events[i]
        table.insert(summary, "[" .. e.ts .. "] (" .. e.kind .. ") " .. e.detail)
    end
    DiagView._refs.body:SetLines(summary)
end

AFN.Navigation.RegisterTab("diagnostics", "Diagnostics", { build = Build, refresh = Refresh })
