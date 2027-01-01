-- AzerothFriendNext: Features/Help.lua (Command Palette & Verified Encyclopedia)

local Help = { _refs = {}, _query = "" }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Command Palette & Help Center" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local eb = AFN.Widgets.CreateEditBox(panel, 420, 22, function(val)
        Help._query = AFN.Compat.Trim(val)
        AFN.Navigation.RefreshActive()
    end)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)

    local btnSearch = AFN.Widgets.CreateButton(panel, "Filter", 76, 22, function()
        Help._query = AFN.Compat.Trim(eb:GetText())
        AFN.Navigation.RefreshActive()
    end)
    btnSearch:SetPoint("LEFT", eb, "RIGHT", 6, 0)

    local btnReset = AFN.Widgets.CreateButton(panel, "Show All", 76, 22, function()
        Help._query = ""
        eb:SetText("")
        AFN.Navigation.RefreshActive()
    end)
    btnReset:SetPoint("LEFT", btnSearch, "RIGHT", 6, 0)

    Help._refs.list = AFN.Widgets.CreateTextArea(panel, 668, 356, 8, -72, 21)
end

local function Refresh()
    if not Help._refs.list then return end
    local rows = AFN.CommandPalette.Search(Help._query, AFN.Permissions.IsDeveloper())
    local lines = { AFN.Theme.HEX.CYAN .. "Slash Commands: /afn, /afn hud, /afn brain, /afn reset, /afn diag" .. AFN.Theme.HEX.RESET }
    local i
    for i = 1, table.getn(rows) do
        local r = rows[i]
        table.insert(lines, "[" .. r.cat .. "|" .. r.kind .. "] " .. r.cmd .. " - " .. r.desc)
    end
    Help._refs.list:SetLines(lines)
end

AFN.Navigation.RegisterTab("help", "Help", { build = Build, refresh = Refresh })
