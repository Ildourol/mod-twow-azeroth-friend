-- AzerothFriendNext: Features/Goals.lua (Feature E)
-- Local goal drafts (persisted per character) + server .af suggest queries.

local Goals = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Goals & Autonomy Planner" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local eb = AFN.Widgets.CreateEditBox(panel, 360, 22)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)
    Goals._refs.input = eb

    local btnAdd = AFN.Widgets.CreateButton(panel, "Add Draft", 82, 22, function()
        local title = AFN.Compat.Trim(eb:GetText())
        if title ~= "" then
            table.insert(AFN.Persistence.GetChar().localGoals, {
                title = AFN.Compat.EscapeSingleLine(title, 120),
                status = "draft",
                ts = AFN.Compat.DateStr(),
            })
            eb:SetText("")
            AFN.Navigation.RefreshActive()
        end
    end, "Add local goal draft (does not auto-execute on server)")
    btnAdd:SetPoint("LEFT", eb, "RIGHT", 6, 0)

    local btnSuggest = AFN.Widgets.CreateButton(panel, "Server Suggest", 104, 22, function()
        local bot = AFN.Transport.SanitizeBotName(AFN.Store.GetSelectedBot())
        if bot then
            AFN.Transport.SendDotCommand(".af suggest " .. bot .. " both", "suggest", bot, false)
        else
            AFN.Store.AddNotification("warn", "goals", AFN.L("ERR_NO_BOT_SELECTED"))
        end
    end, ".af suggest <bot> both")
    btnSuggest:SetPoint("LEFT", btnAdd, "RIGHT", 6, 0)

    local btnClear = AFN.Widgets.CreateButton(panel, "Clear Drafts", 88, 22, function()
        AFN.Widgets.Confirm("Clear Drafts", "Clear all local goal drafts?", function()
            AFN.Persistence.GetChar().localGoals = {}
            AFN.Navigation.RefreshActive()
        end)
    end)
    btnClear:SetPoint("LEFT", btnSuggest, "RIGHT", 6, 0)

    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_SMALL, "Note: Local drafts survive reload without replaying server mutations.", "TOPLEFT", panel, "TOPLEFT", 8, -64)
    Goals._refs.list = AFN.Widgets.CreateTextArea(panel, 668, 344, 8, -88, 20)
end

local function Refresh()
    if not Goals._refs.list then return end
    local lines = { AFN.Theme.HEX.GOLD .. "Local Goal Drafts (User-Authored)" .. AFN.Theme.HEX.RESET }
    local list = AFN.Persistence.GetChar().localGoals or {}
    local i
    for i = 1, table.getn(list) do
        local g = list[i]
        table.insert(lines, tostring(i) .. ". [" .. tostring(g.status) .. "] " .. tostring(g.title))
    end
    table.insert(lines, "")
    table.insert(lines, AFN.Theme.HEX.CYAN .. "Server Ambitions (Authoritative)" .. AFN.Theme.HEX.RESET)
    local ambs = AFN.Store.server.ambitions or {}
    for i = 1, table.getn(ambs) do
        local a = ambs[i]
        table.insert(lines, "- [" .. tostring(a.status) .. " " .. tostring(a.pct) .. "%] " .. tostring(a.title))
    end
    Goals._refs.list:SetLines(lines)
end

AFN.Navigation.RegisterTab("goals", "Goals", { build = Build, refresh = Refresh })
