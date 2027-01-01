-- AzerothFriendNext: Features/Roster.lua (Feature B + V5 Dossier UI)
-- Companion roster, search, select active, claim/release, and local Dossier
-- (favorites, local tags, notes, recents, side-by-side compare).

local Roster = { _refs = {}, _compareWith = nil }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Companion Roster & Dossier" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local eb = AFN.Widgets.CreateEditBox(panel, 160, 22, function(val)
        local name = AFN.Transport.SanitizeBotName(val)
        if name then
            AFN.Store.SetSelectedBot(name)
            AFN.Persistence.GetChar().selectedBot = name
            AFN.Store.UpsertBot(name, {})
            if AFN.Dossier then AFN.Dossier.TouchRecent(name) end
            AFN.Print("Selected companion: " .. name)
            AFN.Navigation.RefreshActive()
        else
            AFN.Store.AddNotification("warn", "roster", "Invalid companion name (single token, no spaces/symbols).")
        end
    end)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -36)
    Roster._refs.input = eb

    local btnSelect = AFN.Widgets.CreateButton(panel, "Select", 60, 22, function()
        local name = AFN.Transport.SanitizeBotName(eb:GetText())
        if name then
            AFN.Store.SetSelectedBot(name)
            AFN.Persistence.GetChar().selectedBot = name
            AFN.Store.UpsertBot(name, {})
            if AFN.Dossier then AFN.Dossier.TouchRecent(name) end
            AFN.Navigation.RefreshActive()
        else
            AFN.Store.AddNotification("warn", "roster", "Invalid companion name (single token, no spaces/symbols).")
        end
    end, "Set active companion name")
    btnSelect:SetPoint("LEFT", eb, "RIGHT", 6, 0)

    local btnSync = AFN.Widgets.CreateButton(panel, "List Bots", 72, 22, function()
        AFN.Transport.RequestRoster(true)
    end, "Send AFUI LIST / .af bots")
    btnSync:SetPoint("LEFT", btnSelect, "RIGHT", 6, 0)

    local btnClaim = AFN.Widgets.CreateButton(panel, "Claim", 58, 22, function()
        local bot = AFN.Transport.SanitizeBotName(eb:GetText()) or AFN.Transport.SanitizeBotName(AFN.Store.GetSelectedBot())
        if bot then
            AFN.Transport.SendDotCommand(".af claim " .. bot, "claim", bot, true)
        else
            AFN.Store.AddNotification("warn", "roster", AFN.L("ERR_NO_BOT_SELECTED"))
        end
    end, "Claim companion (.af claim <bot>)")
    btnClaim:SetPoint("LEFT", btnSync, "RIGHT", 6, 0)

    local btnRelease = AFN.Widgets.CreateButton(panel, "Release", 64, 22, function()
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

    local btnFav = AFN.Widgets.CreateButton(panel, "Fav", 46, 22, function()
        local bot = AFN.Store.GetSelectedBot()
        if bot and AFN.Dossier then
            local on = AFN.Dossier.ToggleFavorite(bot)
            AFN.Print(bot .. (on and " added to favorites." or " removed from favorites."))
            AFN.Navigation.RefreshActive()
        end
    end, "Toggle local favorite for selected companion")
    btnFav:SetPoint("LEFT", btnRelease, "RIGHT", 6, 0)

    local btnCmp = AFN.Widgets.CreateButton(panel, "Compare", 68, 22, function()
        local name = AFN.Transport.SanitizeBotName(eb:GetText())
        if name then
            Roster._compareWith = name
            AFN.Navigation.RefreshActive()
        else
            Roster._compareWith = nil
            AFN.Store.AddNotification("info", "dossier", "Type a second companion name in the box and click Compare.")
            AFN.Navigation.RefreshActive()
        end
    end, "Compare selected companion side-by-side with typed name")
    btnCmp:SetPoint("LEFT", btnFav, "RIGHT", 6, 0)

    local tagEb = AFN.Widgets.CreateEditBox(panel, 110, 22)
    tagEb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -64)
    Roster._refs.tagBox = tagEb

    local btnTag = AFN.Widgets.CreateButton(panel, "Set Tag", 64, 22, function()
        local bot = AFN.Store.GetSelectedBot()
        if bot and AFN.Dossier then
            AFN.Dossier.SetTag(bot, tagEb:GetText())
            tagEb:SetText("")
            AFN.Navigation.RefreshActive()
        end
    end, "Save local tag (client-only; does not alter server AI memory)")
    btnTag:SetPoint("LEFT", tagEb, "RIGHT", 6, 0)

    local noteEb = AFN.Widgets.CreateEditBox(panel, 360, 22)
    noteEb:SetPoint("LEFT", btnTag, "RIGHT", 8, 0)
    Roster._refs.noteBox = noteEb

    local btnNote = AFN.Widgets.CreateButton(panel, "Save Note", 78, 22, function()
        local bot = AFN.Store.GetSelectedBot()
        if bot and AFN.Dossier then
            AFN.Dossier.SetNote(bot, noteEb:GetText())
            noteEb:SetText("")
            AFN.Navigation.RefreshActive()
        end
    end, "Save local dossier note (client-only)")
    btnNote:SetPoint("LEFT", noteEb, "RIGHT", 6, 0)

    Roster._refs.list = AFN.Widgets.CreateTextArea(panel, 668, 336, 8, -96, 19)
end

local function Refresh()
    if not Roster._refs.list then return end
    local bots = AFN.Store.GetBotList()
    local selected = AFN.Store.GetSelectedBot()
    local lines = {}
    local i
    for i = 1, table.getn(bots) do
        local b = bots[i]
        local fav = (AFN.Dossier and AFN.Dossier.IsFavorite(b.name)) and "*" or " "
        local tag = (AFN.Dossier and AFN.Dossier.GetTag(b.name)) or ""
        local marker = (selected == b.name) and (AFN.Theme.HEX.CYAN .. "[ACTIVE] " .. AFN.Theme.HEX.RESET) or "         "
        local clsHex = AFN.Compat.ClassColorHex(b.class)
        local line = marker .. fav .. " " .. AFN.Compat.ColorText(b.name, clsHex) ..
            " | Lv " .. tostring(b.level or "?") ..
            " | " .. tostring(b.activity or "idle") ..
            " | " .. (b.online and "online" or "offline") ..
            (tag ~= "" and (" | [" .. tag .. "]") or "")
        table.insert(lines, line)
    end
    if table.getn(lines) == 0 then
        lines = { "No companions recorded yet. Click 'List Bots' or enter a companion name above." }
    end

    if selected and AFN.Dossier then
        table.insert(lines, "")
        table.insert(lines, AFN.Theme.HEX.GOLD .. "Local Dossier: " .. selected .. " (client-only, separate from AI memory)" .. AFN.Theme.HEX.RESET)
        local note = AFN.Dossier.GetNote(selected)
        table.insert(lines, "Tag: " .. (AFN.Dossier.GetTag(selected) ~= "" and AFN.Dossier.GetTag(selected) or "(none)") ..
            " | Favorite: " .. (AFN.Dossier.IsFavorite(selected) and "YES" or "NO"))
        table.insert(lines, "Note: " .. (note ~= "" and note or "(none)"))
        local recents = AFN.Persistence.GetChar().recentCompanions or {}
        if table.getn(recents) > 0 then
            table.insert(lines, "Recents: " .. table.concat(recents, ", "))
        end
        if Roster._compareWith and Roster._compareWith ~= selected then
            table.insert(lines, "")
            table.insert(lines, AFN.Theme.HEX.CYAN .. "Compare: " .. selected .. " vs " .. Roster._compareWith .. AFN.Theme.HEX.RESET)
            local rows = AFN.Dossier.Compare(selected, Roster._compareWith)
            for i = 1, table.getn(rows) do
                table.insert(lines, "- " .. rows[i].field .. ": " .. tostring(rows[i].a) .. "  |  " .. tostring(rows[i].b))
            end
        end
    end
    Roster._refs.list:SetLines(lines)
end

AFN.Navigation.RegisterTab("roster", "Roster", { build = Build, refresh = Refresh })
