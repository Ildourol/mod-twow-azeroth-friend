-- AzerothFriendNext: Features/DiagnosticsView.lua (Feature V & W)
-- Measured client diagnostics, optional integration status, and session recorder.

local DiagView = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Diagnostics & Session Recorder" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local b1 = AFN.Widgets.CreateButton(panel, "Refresh Metrics", 118, 22, function() AFN.Navigation.RefreshActive() end)
    b1:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)
    local b2 = AFN.Widgets.CreateButton(panel, "Clear Errors", 96, 22, function()
        AFN.Widgets.Confirm("Clear Errors", "Clear diagnostic error buffer?", function()
            AFN.Diagnostics.ClearErrors()
            AFN.Navigation.RefreshActive()
        end)
    end)
    b2:SetPoint("LEFT", b1, "RIGHT", 6, 0)
    local b3 = AFN.Widgets.CreateButton(panel, "Clear Session", 104, 22, function()
        AFN.Widgets.Confirm("Clear Session", "Clear recorded session timeline?", function()
            AFN.SessionRecorder.Clear()
            AFN.Navigation.RefreshActive()
        end)
    end)
    b3:SetPoint("LEFT", b2, "RIGHT", 6, 0)
    local b4 = AFN.Widgets.CreateButton(panel, "Scan Addons", 96, 22, function() AFN.Integrations.Scan(); AFN.Navigation.RefreshActive() end)
    b4:SetPoint("LEFT", b3, "RIGHT", 6, 0)
    local b5 = AFN.Widgets.CreateButton(panel, "Self-Test", 84, 22, function()
        local ok, msg = AFN.Diagnostics.RunSelfTest()
        AFN.Print((ok and "Self-Test PASS: " or "Self-Test ISSUES: ") .. tostring(msg))
        AFN.Navigation.RefreshActive()
    end)
    b5:SetPoint("LEFT", b4, "RIGHT", 6, 0)

    DiagView._refs.body = AFN.Widgets.CreateTextArea(panel, 668, 356, 8, -72, 21)
end

local function Refresh()
    if not DiagView._refs.body then return end
    local summary = AFN.Compat.SplitLines(AFN.Diagnostics.ExportRedactedSummary())
    local q = AFN.Transport.GetQueueSnapshot()
    table.insert(summary, "Command Queue: " .. tostring(q.depth) .. "/" .. tostring(q.maxDepth) ..
        " | Oldest Age: " .. tostring(AFN.Compat.Round(q.oldestAgeSec or 0)) .. "s")
    table.insert(summary, "Server Contract: AzerothFriend V8 (cancel all + gather/craft/AttackPack, autonomy BRAIN| ACK, clean FRIEND_GEAR)")
    local exts = AFN.Extensions and AFN.Extensions.List() or {}
    table.insert(summary, "Registered Extensions: " .. tostring(table.getn(exts)))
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
