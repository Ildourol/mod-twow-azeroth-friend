-- Saved quick-command favorites for AzerothFriendUI (Lua 5.0 / Interface 11200).
-- Pure 7-bit ASCII without BOM.

local MAX_FAVORITE_SLOTS = 10

local hooks = {}
local panel
local headerText
local addEdit
local pinButton
local slotSelectBtn
local moveLeftBtn
local moveRightBtn
local removeBtn
local slotButtons = {}
local selectedSlot = 1
local onChangeListeners = {}

local function TrimText(s)
    if type(s) ~= "string" then
        return ""
    end
    local cleaned = string.gsub(s, "^%s+", "")
    cleaned = string.gsub(cleaned, "%s+$", "")
    return cleaned
end

local function PrintMsg(msg)
    if hooks.Print then
        hooks.Print(msg)
    elseif DEFAULT_CHAT_FRAME and DEFAULT_CHAT_FRAME.AddMessage then
        DEFAULT_CHAT_FRAME:AddMessage(tostring(msg))
    end
end

local function GetColors()
    if hooks.COLORS then
        return hooks.COLORS
    end
    return {
        HEADER = "|cFFFFD700",
        SUBHEADER = "|cFF00BFFF",
        LABEL = "|cFF66D9EF",
        VALUE = "|cFFFFFFFF",
        SUCCESS = "|cFF55FF55",
        WARNING = "|cFFFFFF00",
        ALERT = "|cFFFF4444",
        MUTED = "|cFF999999",
        RESET = "|r",
    }
end

local function GetBotCacheTable()
    if hooks.GetBotCache then
        return hooks.GetBotCache()
    end
    return BotCache
end

local function GetSavedFavorites()
    if hooks.GetSettings then
        local s = hooks.GetSettings()
        if s then
            if type(s.favorites) ~= "table" then
                s.favorites = {}
            end
            return s.favorites
        end
    end
    AzerothFriendUIDB = AzerothFriendUIDB or {}
    AzerothFriendUIDB.characters = AzerothFriendUIDB.characters or {}
    local playerName = (UnitName and UnitName("player")) or "Default"
    AzerothFriendUIDB.characters[playerName] = AzerothFriendUIDB.characters[playerName] or {}
    if type(AzerothFriendUIDB.characters[playerName].favorites) ~= "table" then
        AzerothFriendUIDB.characters[playerName].favorites = {}
    end
    return AzerothFriendUIDB.characters[playerName].favorites
end

local function NormalizeActionName(raw)
    local cleaned = string.lower(TrimText(raw or ""))
    if cleaned == "" then
        return nil
    end
    if not AF_Match(cleaned, "^[%w_%-]+$") then
        return nil
    end
    return cleaned
end

local function ParseQuickInput(raw)
    local text = TrimText(raw or "")
    if text == "" then
        return nil, ""
    end
    local head, tail = AF_Match(text, "^(%S+)%s*(.*)$")
    local action = NormalizeActionName(head)
    if not action then
        return nil, ""
    end
    return action, TrimText(tail or "")
end

local function FindCatalogEntry(actionName)
    local cache = GetBotCacheTable()
    if not cache or type(cache.apiCatalog) ~= "table" then
        return nil
    end
    local target = string.lower(tostring(actionName or ""))
    for _, entry in ipairs(cache.apiCatalog) do
        if entry and entry.name and string.lower(tostring(entry.name)) == target then
            return entry
        end
    end
    return nil
end

local function IsActionSupported(actionName)
    local normalized = NormalizeActionName(actionName)
    if not normalized then
        return false, "Invalid action name"
    end
    local cache = GetBotCacheTable()
    if cache and cache.apiExecution == "DISABLED" then
        return false, "Bot API execution disabled by server"
    end
    if cache and cache.apiCatalogLoaded then
        if not FindCatalogEntry(normalized) then
            return false, "Unsupported action (not in typed action catalog)"
        end
    end
    return true, nil
end

local function IsFavoriteAvailable(fav)
    if type(fav) ~= "table" then
        return false, "Empty favorite slot"
    end
    local supported, reason = IsActionSupported(fav.action)
    if not supported then
        return false, reason
    end
    local cache = GetBotCacheTable()
    if not cache or not cache.name or cache.name == "" then
        return false, "Select a companion first"
    end
    return true, nil
end

local function NotifyChanged()
    for _, listener in ipairs(onChangeListeners) do
        if type(listener) == "function" then
            listener()
        end
    end
end

local function FormatSlotDisplay(fav)
    if not fav then
        return ""
    end
    local label = fav.label
    if not label or label == "" then
        label = fav.action or ""
    end
    if string.len(label) > 13 then
        label = string.sub(label, 1, 11) .. ".."
    end
    return label
end

local function ClampSelectedSlot(count)
    if count <= 0 then
        selectedSlot = 1
        return
    end
    if selectedSlot < 1 then
        selectedSlot = 1
    elseif selectedSlot > count then
        selectedSlot = count
    end
end

local function RefreshUI()
    local list = GetSavedFavorites()
    local count = table.getn(list)
    ClampSelectedSlot(count)

    if not panel then
        return
    end

    local C = GetColors()
    if headerText then
        headerText:SetText(C.SUBHEADER .. "Quick-Command Favorites" .. C.RESET ..
            C.MUTED .. " (" .. tostring(count) .. "/" .. tostring(MAX_FAVORITE_SLOTS) .. ")" .. C.RESET)
    end

    if slotSelectBtn then
        if count > 0 then
            slotSelectBtn:SetText("Slot " .. tostring(selectedSlot) .. "/" .. tostring(count))
            slotSelectBtn:Enable()
        else
            slotSelectBtn:SetText("Slot -")
            slotSelectBtn:Disable()
        end
    end

    if moveLeftBtn then
        if count > 1 and selectedSlot > 1 then moveLeftBtn:Enable() else moveLeftBtn:Disable() end
    end
    if moveRightBtn then
        if count > 1 and selectedSlot < count then moveRightBtn:Enable() else moveRightBtn:Disable() end
    end
    if removeBtn then
        if count > 0 and list[selectedSlot] then removeBtn:Enable() else removeBtn:Disable() end
    end

    for i = 1, MAX_FAVORITE_SLOTS do
        local btn = slotButtons[i]
        if btn then
            local fav = list[i]
            if fav then
                local supported, supportReason = IsActionSupported(fav.action)
                local available, availReason = IsFavoriteAvailable(fav)
                local display = FormatSlotDisplay(fav)
                local prefix = (i == selectedSlot) and (C.HEADER .. "*" .. C.RESET) or ""
                if not supported then
                    btn:SetText(prefix .. C.MUTED .. display .. " [N/A]" .. C.RESET)
                    btn:Disable()
                elseif not available then
                    btn:SetText(prefix .. C.MUTED .. display .. C.RESET)
                    btn:Disable()
                else
                    btn:SetText(prefix .. C.VALUE .. display .. C.RESET)
                    btn:Enable()
                end
                btn.favReason = availReason or supportReason
                btn.favEntry = fav
                btn:Show()
            else
                btn:SetText(C.MUTED .. "[" .. tostring(i) .. "]" .. C.RESET)
                btn:Disable()
                btn.favReason = "Empty slot"
                btn.favEntry = nil
                btn:Show()
            end
        end
    end
end

local function AddFavorite(rawInput, customLabel)
    local C = GetColors()
    local action, params = ParseQuickInput(rawInput)
    if not action then
        local msg = "Enter a valid typed action name (letters, digits, '_' or '-')."
        PrintMsg(C.ALERT .. "AzerothFriend: " .. msg .. C.RESET)
        return false, msg
    end

    local cache = GetBotCacheTable()
    if cache and cache.apiCatalogLoaded and not FindCatalogEntry(action) then
        local msg = "Action '" .. action .. "' is not in the server typed action catalog."
        PrintMsg(C.ALERT .. "AzerothFriend: " .. msg .. C.RESET)
        return false, msg
    end

    local list = GetSavedFavorites()
    local count = table.getn(list)
    for idx, entry in ipairs(list) do
        if entry and entry.action == action and (entry.params or "") == params then
            selectedSlot = idx
            RefreshUI()
            local msg = "Action '" .. action .. "' is already pinned in slot " .. tostring(idx) .. "."
            PrintMsg(C.WARNING .. "AzerothFriend: " .. msg .. C.RESET)
            return false, msg
        end
    end

    if count >= MAX_FAVORITE_SLOTS then
        local msg = "Favorites limit reached (max " .. tostring(MAX_FAVORITE_SLOTS) .. " slots)."
        PrintMsg(C.ALERT .. "AzerothFriend: " .. msg .. C.RESET)
        return false, msg
    end

    local label = TrimText(customLabel or "")
    if label == "" then
        label = action
    end

    table.insert(list, {
        action = action,
        params = params,
        label = label,
    })
    selectedSlot = table.getn(list)
    NotifyChanged()
    RefreshUI()
    PrintMsg(C.SUCCESS .. "AzerothFriend: Pinned '" .. action .. "' to favorite slot " .. tostring(selectedSlot) .. "." .. C.RESET)
    return true, selectedSlot
end

local function ResolveSlotIndex(slotOrAction)
    local list = GetSavedFavorites()
    local idx = tonumber(slotOrAction)
    if idx then
        if idx >= 1 and idx <= table.getn(list) then
            return idx
        end
        return nil
    end
    local target = NormalizeActionName(slotOrAction)
    if not target then
        return nil
    end
    for i, entry in ipairs(list) do
        if entry and entry.action == target then
            return i
        end
    end
    return nil
end

local function RemoveFavorite(slotOrAction)
    local C = GetColors()
    local list = GetSavedFavorites()
    local idx = ResolveSlotIndex(slotOrAction)
    if not idx then
        local msg = "Favorite slot not found."
        PrintMsg(C.ALERT .. "AzerothFriend: " .. msg .. C.RESET)
        return false, msg
    end
    local removed = table.remove(list, idx)
    ClampSelectedSlot(table.getn(list))
    NotifyChanged()
    RefreshUI()
    PrintMsg(C.WARNING .. "AzerothFriend: Removed favorite '" .. tostring(removed and removed.action or idx) .. "'." .. C.RESET)
    return true, removed
end

local function MoveFavorite(fromSlot, toSlot)
    local C = GetColors()
    local list = GetSavedFavorites()
    local count = table.getn(list)
    local src = tonumber(fromSlot)
    local dst = tonumber(toSlot)
    if not src or not dst or src < 1 or src > count or dst < 1 or dst > count then
        local msg = "Invalid favorite slot range."
        PrintMsg(C.ALERT .. "AzerothFriend: " .. msg .. C.RESET)
        return false, msg
    end
    if src == dst then
        return true, dst
    end
    local item = table.remove(list, src)
    table.insert(list, dst, item)
    selectedSlot = dst
    NotifyChanged()
    RefreshUI()
    return true, dst
end

local function ClearFavorites()
    local list = GetSavedFavorites()
    while table.getn(list) > 0 do
        table.remove(list)
    end
    selectedSlot = 1
    NotifyChanged()
    RefreshUI()
    return true
end

local function ExecuteFavorite(slotOrAction)
    local C = GetColors()
    local list = GetSavedFavorites()
    local idx = ResolveSlotIndex(slotOrAction)
    if not idx then
        local msg = "Favorite slot not found."
        PrintMsg(C.ALERT .. "AzerothFriend: " .. msg .. C.RESET)
        return false, msg
    end

    local fav = list[idx]
    local available, reason = IsFavoriteAvailable(fav)
    if not available then
        PrintMsg(C.ALERT .. "AzerothFriend: Cannot run '" .. tostring(fav and fav.action or "") .. "' - " .. tostring(reason) .. "." .. C.RESET)
        return false, reason
    end

    selectedSlot = idx
    if hooks.SendAction then
        hooks.SendAction(fav.action, fav.params or "")
    end
    RefreshUI()
    return true, fav.action
end

local function ShowSlotTooltip(btn, slotIndex)
    if not btn or not GameTooltip then
        return
    end
    local list = GetSavedFavorites()
    local fav = list[slotIndex]
    GameTooltip:SetOwner(btn, "ANCHOR_TOP")
    if not fav then
        GameTooltip:AddLine("Favorite Slot " .. tostring(slotIndex) .. " (Empty)", 0.7, 0.7, 0.7)
        GameTooltip:AddLine("Enter a typed action above and click Pin, or use /af fav add <action>.", 0.6, 0.6, 0.6, true)
    else
        local supported, supportReason = IsActionSupported(fav.action)
        local available, availReason = IsFavoriteAvailable(fav)
        GameTooltip:AddLine("Slot " .. tostring(slotIndex) .. ": " .. tostring(fav.action), 1, 0.82, 0)
        if fav.params and fav.params ~= "" then
            GameTooltip:AddLine("Params: " .. tostring(fav.params), 0.8, 0.9, 1, true)
        end
        if not supported then
            GameTooltip:AddLine("Disabled: " .. tostring(supportReason), 1, 0.3, 0.3, true)
        elseif not available then
            GameTooltip:AddLine("Unavailable: " .. tostring(availReason), 1, 0.7, 0.2, true)
        else
            GameTooltip:AddLine("Click to run .af action " .. tostring(fav.action), 0.3, 1, 0.3, true)
        end
    end
    GameTooltip:Show()
end

local function HideSlotTooltip(btn)
    if hooks.HideTooltip then
        hooks.HideTooltip(btn)
    elseif GameTooltip and GameTooltip.Hide then
        GameTooltip:Hide()
    end
end

local function AttachPanel(parentPanel, anchorBelow)
    if panel or not parentPanel then
        return panel
    end
    local C = GetColors()

    panel = CreateFrame("Frame", "AzerothFriendFavoritesPanel", parentPanel)
    if anchorBelow then
        panel:SetPoint("TOPLEFT", anchorBelow, "BOTTOMLEFT", 0, -6)
    else
        panel:SetPoint("BOTTOMLEFT", parentPanel, "BOTTOMLEFT", 4, 18)
    end
    panel:SetPoint("BOTTOMRIGHT", parentPanel, "BOTTOMRIGHT", -4, 18)

    headerText = panel:CreateFontString("AzerothFriendFavoritesHeader", "OVERLAY", "GameFontNormalSmall")
    headerText:SetPoint("TOPLEFT", panel, "TOPLEFT", 0, 0)
    headerText:SetText(C.SUBHEADER .. "Quick-Command Favorites" .. C.RESET)

    addEdit = CreateFrame("EditBox", "AzerothFriendFavActionEdit", panel, "InputBoxTemplate")
    AF_SetSize(addEdit, 140, 20)
    addEdit:SetPoint("LEFT", headerText, "RIGHT", 8, 0)
    addEdit:SetAutoFocus(false)
    if AF_TrackFocus then AF_TrackFocus(addEdit) end
    addEdit:SetMaxLetters(120)
    addEdit:SetScript("OnEscapePressed", function()
        local self = this
        if self and self.ClearFocus then self:ClearFocus() end
    end)

    pinButton = CreateFrame("Button", "AzerothFriendFavPinBtn", panel, "UIPanelButtonTemplate")
    AF_SetSize(pinButton, 42, 20)
    pinButton:SetPoint("LEFT", addEdit, "RIGHT", 4, 0)
    pinButton:SetText("Pin")
    pinButton:SetScript("OnClick", function()
        local text = addEdit and addEdit:GetText() or ""
        local ok = AddFavorite(text)
        if ok and addEdit then
            addEdit:SetText("")
            addEdit:ClearFocus()
        end
    end)

    moveLeftBtn = CreateFrame("Button", "AzerothFriendFavMoveLeftBtn", panel, "UIPanelButtonTemplate")
    AF_SetSize(moveLeftBtn, 22, 20)
    moveLeftBtn:SetPoint("LEFT", pinButton, "RIGHT", 8, 0)
    moveLeftBtn:SetText("<")
    moveLeftBtn:SetScript("OnClick", function()
        if selectedSlot > 1 then
            MoveFavorite(selectedSlot, selectedSlot - 1)
        end
    end)

    slotSelectBtn = CreateFrame("Button", "AzerothFriendFavSlotSelectBtn", panel, "UIPanelButtonTemplate")
    AF_SetSize(slotSelectBtn, 62, 20)
    slotSelectBtn:SetPoint("LEFT", moveLeftBtn, "RIGHT", 2, 0)
    slotSelectBtn:SetText("Slot -")
    slotSelectBtn:SetScript("OnClick", function()
        local count = table.getn(GetSavedFavorites())
        if count <= 0 then
            selectedSlot = 1
        else
            selectedSlot = selectedSlot + 1
            if selectedSlot > count then
                selectedSlot = 1
            end
        end
        RefreshUI()
    end)

    moveRightBtn = CreateFrame("Button", "AzerothFriendFavMoveRightBtn", panel, "UIPanelButtonTemplate")
    AF_SetSize(moveRightBtn, 22, 20)
    moveRightBtn:SetPoint("LEFT", slotSelectBtn, "RIGHT", 2, 0)
    moveRightBtn:SetText(">")
    moveRightBtn:SetScript("OnClick", function()
        local count = table.getn(GetSavedFavorites())
        if selectedSlot < count then
            MoveFavorite(selectedSlot, selectedSlot + 1)
        end
    end)

    removeBtn = CreateFrame("Button", "AzerothFriendFavRemoveBtn", panel, "UIPanelButtonTemplate")
    AF_SetSize(removeBtn, 56, 20)
    removeBtn:SetPoint("LEFT", moveRightBtn, "RIGHT", 4, 0)
    removeBtn:SetText("Remove")
    removeBtn:SetScript("OnClick", function()
        RemoveFavorite(selectedSlot)
    end)

    for i = 1, MAX_FAVORITE_SLOTS do
        local slotIndex = i
        local btn = CreateFrame("Button", "AzerothFriendFavSlot" .. tostring(slotIndex) .. "Btn", panel, "UIPanelButtonTemplate")
        AF_SetSize(btn, 122, 22)
        if slotIndex == 1 then
            btn:SetPoint("TOPLEFT", headerText, "BOTTOMLEFT", 0, -6)
        elseif slotIndex == 6 then
            btn:SetPoint("TOPLEFT", slotButtons[1], "BOTTOMLEFT", 0, -4)
        else
            btn:SetPoint("LEFT", slotButtons[slotIndex - 1], "RIGHT", 4, 0)
        end
        btn:SetScript("OnClick", function()
            ExecuteFavorite(slotIndex)
        end)
        btn:SetScript("OnEnter", function()
            ShowSlotTooltip(this or btn, slotIndex)
        end)
        btn:SetScript("OnLeave", function()
            HideSlotTooltip(this or btn)
        end)
        slotButtons[slotIndex] = btn
    end

    RefreshUI()
    return panel
end

local function HandleSlash(arg)
    local C = GetColors()
    local raw = TrimText(arg or "")
    local sub, rest = AF_Match(raw, "^(%S+)%s*(.*)$")
    sub = string.lower(sub or "")
    rest = TrimText(rest or "")

    if sub == "" or sub == "list" then
        local list = GetSavedFavorites()
        local count = table.getn(list)
        PrintMsg(C.HEADER .. "=== Quick-Command Favorites (" .. tostring(count) .. "/" .. tostring(MAX_FAVORITE_SLOTS) .. ") ===" .. C.RESET)
        if count == 0 then
            PrintMsg(C.MUTED .. "No favorites pinned. Use /af fav add <action> [params]." .. C.RESET)
            return true
        end
        for i, fav in ipairs(list) do
            local available, reason = IsFavoriteAvailable(fav)
            local statusTag = available and (C.SUCCESS .. "[READY]" .. C.RESET) or (C.ALERT .. "[DISABLED: " .. tostring(reason) .. "]" .. C.RESET)
            local p = (fav.params and fav.params ~= "") and (" " .. fav.params) or ""
            PrintMsg(C.LABEL .. tostring(i) .. ". " .. C.VALUE .. tostring(fav.action) .. p .. C.RESET .. " " .. statusTag)
        end
        return true
    elseif sub == "add" or sub == "pin" then
        AddFavorite(rest)
        return true
    elseif sub == "remove" or sub == "unpin" or sub == "del" then
        RemoveFavorite(rest ~= "" and rest or selectedSlot)
        return true
    elseif sub == "move" then
        local fromStr, toStr = AF_Match(rest, "^(%d+)%s+(%d+)$")
        if not fromStr or not toStr then
            PrintMsg(C.WARNING .. "Usage: /af fav move <fromSlot> <toSlot>" .. C.RESET)
            return true
        end
        MoveFavorite(tonumber(fromStr), tonumber(toStr))
        return true
    elseif sub == "run" or sub == "exec" then
        ExecuteFavorite(rest ~= "" and rest or selectedSlot)
        return true
    elseif sub == "clear" then
        ClearFavorites()
        PrintMsg(C.WARNING .. "AzerothFriend: Cleared all quick-command favorites." .. C.RESET)
        return true
    end

    PrintMsg(C.WARNING .. "Usage: /af fav [list|add <action>|remove <slot>|move <from> <to>|run <slot>|clear]" .. C.RESET)
    return true
end

local function Init(newHooks)
    if type(newHooks) == "table" then
        for k, v in pairs(newHooks) do
            hooks[k] = v
        end
    end
end

local function OnChange(fn)
    if type(fn) == "function" then
        table.insert(onChangeListeners, fn)
    end
end

AFFavorites = {
    MAX_SLOTS = MAX_FAVORITE_SLOTS,
    Init = Init,
    AttachPanel = AttachPanel,
    Refresh = RefreshUI,
    List = function() return AF_CopyTable(GetSavedFavorites()) end,
    GetSelectedSlot = function() return selectedSlot end,
    SetSelectedSlot = function(slot)
        local n = table.getn(GetSavedFavorites())
        local idx = tonumber(slot)
        if idx and idx >= 1 and idx <= n then
            selectedSlot = idx
            RefreshUI()
            return true
        end
        return false
    end,
    Add = AddFavorite,
    Remove = RemoveFavorite,
    Move = MoveFavorite,
    Clear = ClearFavorites,
    Execute = ExecuteFavorite,
    IsSupported = IsActionSupported,
    IsAvailable = IsFavoriteAvailable,
    HandleSlash = HandleSlash,
    OnChange = OnChange,
}

function AFGetFavorites()
    return AFFavorites
end
