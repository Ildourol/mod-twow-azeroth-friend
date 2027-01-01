-- AzerothFriendNext: Features/MapOverlay.lua (Feature T)
-- Manual pins, observed coordinates, and meeting points (zero invented positions).

local MapOverlay = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Map Pins & Session Waypoints" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local eb = AFN.Widgets.CreateEditBox(panel, 300, 22)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)
    MapOverlay._refs.input = eb

    local btnPin = AFN.Widgets.CreateButton(panel, "Pin Current Spot", 118, 22, function()
        AFN.Store.RefreshObserved()
        local obs = AFN.Store.observed
        local label = AFN.Compat.Trim(eb:GetText())
        if label == "" then
            label = (obs.subZone ~= "" and obs.subZone) or (obs.zone ~= "" and obs.zone) or "Manual Pin"
        end
        table.insert(AFN.Persistence.GetChar().mapPins, {
            label = AFN.Compat.EscapeSingleLine(label, 64),
            zone = obs.zone or "unknown",
            x = obs.x,
            y = obs.y,
            ts = AFN.Compat.DateStr(),
        })
        eb:SetText("")
        AFN.Navigation.RefreshActive()
    end)
    btnPin:SetPoint("LEFT", eb, "RIGHT", 6, 0)

    local btnClear = AFN.Widgets.CreateButton(panel, "Clear Pins", 84, 22, function()
        AFN.Widgets.Confirm("Clear Pins", "Delete all saved manual map pins?", function()
            AFN.Persistence.GetChar().mapPins = {}
            AFN.Navigation.RefreshActive()
        end)
    end)
    btnClear:SetPoint("LEFT", btnPin, "RIGHT", 6, 0)

    MapOverlay._refs.list = AFN.Widgets.CreateTextArea(panel, 668, 356, 8, -72, 21)
end

local function Refresh()
    if not MapOverlay._refs.list then return end
    local pins = AFN.Persistence.GetChar().mapPins or {}
    local lines = { "Saved Manual Pins (Client-Authored):" }
    local i
    for i = 1, table.getn(pins) do
        local p = pins[i]
        local coord = (p.x and p.y) and (tostring(p.x) .. ", " .. tostring(p.y)) or "coords unavailable"
        table.insert(lines, tostring(i) .. ". " .. tostring(p.label) .. " - " .. tostring(p.zone) .. " (" .. coord .. ")")
    end
    if table.getn(pins) == 0 then
        table.insert(lines, "(no pins saved yet)")
    end
    MapOverlay._refs.list:SetLines(lines)
end

AFN.Navigation.RegisterTab("map", "Map", { build = Build, refresh = Refresh })
