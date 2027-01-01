-- AzerothFriendNext: Features/Character.lua (Feature H)
-- Verified companion gear/bags/craftlist/choices inspection + local shopping list.

local Character = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Character, Gear & Inventory" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local actions = {
        { label = "Inspect Gear", cmd = "gear" },
        { label = "Inspect Bags", cmd = "bags" },
        { label = "Craft List",   cmd = "craftlist" },
        { label = "Choices",      cmd = "choices" },
    }
    local i
    for i = 1, table.getn(actions) do
        local a = actions[i]
        local b = AFN.Widgets.CreateButton(panel, a.label, 120, 24, function()
            local bot = AFN.Transport.ResolveTargetBot()
            if bot then
                AFN.Transport.SendDotCommand(".af " .. a.cmd .. " " .. bot, a.cmd, bot, false)
            else
                AFN.Store.AddNotification("warn", "character", AFN.L("ERR_NO_BOT_SELECTED"))
            end
        end, ".af " .. a.cmd .. " <bot>")
        b:SetPoint("TOPLEFT", panel, "TOPLEFT", 8 + (i - 1) * 126, -36)
    end

    local eb = AFN.Widgets.CreateEditBox(panel, 280, 22)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -70)

    local btnAdd = AFN.Widgets.CreateButton(panel, "Add Shopping Item", 130, 22, function()
        local item = AFN.Compat.Trim(eb:GetText())
        if item ~= "" then
            table.insert(AFN.Persistence.GetChar().shoppingList, AFN.Compat.EscapeSingleLine(item, 80))
            eb:SetText("")
            AFN.Navigation.RefreshActive()
        end
    end)
    btnAdd:SetPoint("LEFT", eb, "RIGHT", 6, 0)

    Character._refs.body = AFN.Widgets.CreateTextArea(panel, 668, 326, 8, -102, 19)
end

local function Refresh()
    if not Character._refs.body then return end
    local selected = AFN.Store.GetSelectedBot() or ""
    local botRec = AFN.Store.server.bots[selected]
    local botKey = AFN.Transport.InspectionKey(botRec and botRec.guid or nil, selected)
    local allIns = AFN.Store.server.inspectionsByBot or {}
    local ins = allIns[botKey] or allIns[AFN.Transport.InspectionKey(nil, selected)] or {}
    local lines = {
        "Selected Companion: " .. (selected ~= "" and selected or "None") .. " (key=" .. botKey .. ")",
        "Inspections are isolated per companion so Bot A data never appears under Bot B.",
        "Automatic purchases / destructive item actions remain disabled without explicit confirmation.",
    }
    local tags = { "FRIEND_GEAR", "FRIEND_BAGS", "FRIEND_CRAFT", "FRIEND_CHOICES" }
    local ti
    for ti = 1, table.getn(tags) do
        local tagKey = tags[ti]
        local rec = ins[tagKey]
        if rec then
            table.insert(lines, "[" .. rec.ts .. "] " .. tagKey .. ": " .. tostring(rec.body))
        else
            table.insert(lines, "[-] " .. tagKey .. ": (not yet fetched for this companion)")
        end
    end
    table.insert(lines, "")
    table.insert(lines, AFN.Theme.HEX.CYAN .. "Local Shopping List" .. AFN.Theme.HEX.RESET)
    local list = AFN.Persistence.GetChar().shoppingList or {}
    local i
    for i = 1, table.getn(list) do
        table.insert(lines, "- " .. tostring(list[i]))
    end
    if table.getn(list) == 0 then
        table.insert(lines, "(empty)")
    end
    Character._refs.body:SetLines(lines)
end

AFN.Navigation.RegisterTab("character", "Character", { build = Build, refresh = Refresh })
