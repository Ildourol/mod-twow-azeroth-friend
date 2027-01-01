-- AzerothFriendNext: Features/Goals.lua (Feature E + Milestones Journal UI)
-- Local goal drafts, server .af suggest queries, and local milestone journal.

local Goals = { _refs = {}, _filter = "all" }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Goals, Autonomy & Milestones" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local eb = AFN.Widgets.CreateEditBox(panel, 280, 22)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)
    Goals._refs.input = eb

    local btnAdd = AFN.Widgets.CreateButton(panel, "Add Draft", 76, 22, function()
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

    local btnMs = AFN.Widgets.CreateButton(panel, "Log Milestone", 92, 22, function()
        local title = AFN.Compat.Trim(eb:GetText())
        if title ~= "" and AFN.Milestones then
            local id = string.lower(string.gsub(title, "[^A-Za-z0-9_]", "_"))
            AFN.Milestones.Complete(id, title, "Recorded manually in addon journal")
            eb:SetText("")
            AFN.Navigation.RefreshActive()
        end
    end, "Record a local milestone (NOT a server achievement)")
    btnMs:SetPoint("LEFT", btnAdd, "RIGHT", 6, 0)

    local btnSuggest = AFN.Widgets.CreateButton(panel, "Suggest", 66, 22, function()
        local bot = AFN.Transport.SanitizeBotName(AFN.Store.GetSelectedBot())
        if bot then
            AFN.Transport.SendDotCommand(".af suggest " .. bot .. " both", "suggest", bot, false)
        else
            AFN.Store.AddNotification("warn", "goals", AFN.L("ERR_NO_BOT_SELECTED"))
        end
    end, ".af suggest <bot> both")
    btnSuggest:SetPoint("LEFT", btnMs, "RIGHT", 6, 0)

    local btnFilter = AFN.Widgets.CreateButton(panel, "View: all", 78, 22, function()
        if Goals._filter == "all" then
            Goals._filter = "milestones"
        elseif Goals._filter == "milestones" then
            Goals._filter = "goals"
        else
            Goals._filter = "all"
        end
        AFN.Navigation.RefreshActive()
    end, "Filter view: all / milestones / goals")
    btnFilter:SetPoint("LEFT", btnSuggest, "RIGHT", 6, 0)
    Goals._refs.filterBtn = btnFilter

    local btnClear = AFN.Widgets.CreateButton(panel, "Clear", 54, 22, function()
        AFN.Widgets.Confirm("Clear Drafts", "Clear all local goal drafts?", function()
            AFN.Persistence.GetChar().localGoals = {}
            AFN.Navigation.RefreshActive()
        end)
    end)
    btnClear:SetPoint("LEFT", btnFilter, "RIGHT", 6, 0)

    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_SMALL, "Note: Local drafts & milestones survive reload without replaying server mutations.", "TOPLEFT", panel, "TOPLEFT", 8, -64)
    Goals._refs.list = AFN.Widgets.CreateTextArea(panel, 668, 344, 8, -88, 20)
end

local function Refresh()
    if not Goals._refs.list then return end
    if Goals._refs.filterBtn then
        Goals._refs.filterBtn:SetLabel("View: " .. Goals._filter)
    end
    local lines = {}
    local i
    if Goals._filter == "all" or Goals._filter == "goals" then
        table.insert(lines, AFN.Theme.HEX.GOLD .. "Local Goal Drafts (User-Authored)" .. AFN.Theme.HEX.RESET)
        local list = AFN.Persistence.GetChar().localGoals or {}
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
        table.insert(lines, "")
    end
    if Goals._filter == "all" or Goals._filter == "milestones" then
        table.insert(lines, AFN.Theme.HEX.GOLD .. "Local Milestone Journal (Client-Only)" .. AFN.Theme.HEX.RESET)
        local ms = AFN.Milestones and AFN.Milestones.List() or {}
        if table.getn(ms) == 0 then
            table.insert(lines, "(no milestones logged yet - type a title above and click Log Milestone)")
        else
            for i = 1, table.getn(ms) do
                table.insert(lines, "[" .. tostring(ms[i].ts) .. "] " .. tostring(ms[i].title))
            end
        end
    end
    Goals._refs.list:SetLines(lines)
end

AFN.Navigation.RegisterTab("goals", "Goals", { build = Build, refresh = Refresh })
