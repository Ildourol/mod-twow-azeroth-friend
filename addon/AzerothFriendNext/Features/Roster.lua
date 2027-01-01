-- AzerothFriendNext: Features/Roster.lua (Feature B)
-- Companion roster, search, select active, claim/release, and manual entry.

local Roster = { _refs = {}, _filter = "" }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Companion Roster" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local eb = AFN.Widgets.CreateEditBox(panel, 180, 22, function(val)
        local name = AFN.Transport.SanitizeBotName(val)
        if name then
            AFN.Store.SetSelectedBot(name)
            AFN.Persistence.GetChar().selectedBot = name
            AFN.Store.UpsertBot(name, {})
            AFN.Print("Selected companion: " .. name)
            AFN.Navigation.RefreshActive()
        else
            AFN.Store.AddNotification("warn", "roster", "Invalid companion name (single token, no spaces/symbols).")
        end
    end)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)
    Roster._refs.input = eb

    local btnSelect = AFN.Widgets.CreateButton(panel, "Select", 68, 22, function()
        local name = AFN.Transport.SanitizeBotName(eb:GetText())
        if name then
            AFN.Store.SetSelectedBot(name)
            AFN.Persistence.GetChar().selectedBot = name
            AFN.Store.UpsertBot(name, {})
            AFN.Navigation.RefreshActive()
        else
            AFN.Store.AddNotification("warn", "roster", "Invalid companion name (single token, no spaces/symbols).")
        end
    end, "Set active companion name")
    btnSelect:SetPoint("LEFT", eb, "RIGHT", 6, 0)

    local btnSync = AFN.Widgets.CreateButton(panel, "List Bots", 76, 22, function()
        AFN.Transport.RequestRoster()
    end, "Send AFUI LIST / .af bots")
    btnSync:SetPoint("LEFT", btnSelect, "RIGHT", 6, 0)

    local btnClaim = AFN.Widgets.CreateButton(panel, "Claim", 66, 22, function()
        local bot = AFN.Transport.SanitizeBotName(eb:GetText()) or AFN.Transport.SanitizeBotName(AFN.Store.GetSelectedBot())
        if bot then
            AFN.Transport.SendDotCommand(".af claim " .. bot, "claim", bot, true)
        else
            AFN.Store.AddNotification("warn", "roster", AFN.L("ERR_NO_BOT_SELECTED"))
        end
    end, "Claim companion (.af claim <bot>)")
    btnClaim:SetPoint("LEFT", btnSync, "RIGHT", 6, 0)

    local btnRelease = AFN.Widgets.CreateButton(panel, "Release", 66, 22, function()
        local bot = AFN.Transport.SanitizeBotName(eb:GetText()) or AFN.Transport.SanitizeBotName(AFN.Store.GetSelectedBot())
        if bot then
            AFN.Widgets.Confirm("Release Companion", "Release '" .. bot .. "'?", function()
                AFN.Transport.SendDotCommand(".af release " .. bot, "release", bot, true)
            end)
        else
            AFN.Store.AddNotification("warn", "roster", AFN.L("ERR_NO_BOT_SELECTED"))
        end
    end, "Release companion (.af release <bot>)")
    btnRelease:SetPoint("LEFT", btnClaim, "RIGHT", 6, 0)

    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_SMALL, "Tip: type a companion name above or click List Bots to query owned bots.", "TOPLEFT", panel, "TOPLEFT", 8, -64)
    Roster._refs.list = AFN.Widgets.CreateTextArea(panel, 668, 344, 8, -88, 20)
end

local function Refresh()
    if not Roster._refs.list then return end
    local bots = AFN.Store.GetBotList()
    local selected = AFN.Store.GetSelectedBot()
    local lines = {}
    local i
    for i = 1, table.getn(bots) do
        local b = bots[i]
        local marker = (selected == b.name) and (AFN.Theme.HEX.CYAN .. "[ACTIVE] " .. AFN.Theme.HEX.RESET) or "         "
        local clsHex = AFN.Compat.ClassColorHex(b.class)
        local line = marker .. AFN.Compat.ColorText(b.name, clsHex) ..
            " | Lv " .. tostring(b.level or "?") ..
            " | " .. tostring(b.activity or "idle") ..
            " | Autonomy: " .. tostring(b.autonomy or "unknown") ..
            " | Zone: " .. tostring(b.zone or "?") ..
            " | " .. (b.owned and "owned" or "unverified")
        table.insert(lines, line)
    end
    if table.getn(lines) == 0 then
        lines = { "No companions recorded yet. Click 'List Bots' or enter a companion name above." }
    end
    Roster._refs.list:SetLines(lines)
end

AFN.Navigation.RegisterTab("roster", "Roster", { build = Build, refresh = Refresh })
