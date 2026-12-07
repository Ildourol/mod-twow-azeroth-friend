-- ============================================================================
-- AzerothFriendClassGrids.lua
-- Sub-views inside Tab 10 (Party) for Class & Buffs (Paladin Blessing Grid,
-- Shaman Totem Picker & Presets, Class Choices) and Economy & Errands.
-- Vanilla Lua 5.0 / Interface 11200 (Turtle WoW 1.18.1). Pure 7-bit ASCII.
-- ============================================================================

local COLORS = {
    HEADER    = "|cFF00BFFF",
    SUBHEADER = "|cFFFFD27A",
    LABEL     = "|cFFAAAAAA",
    VALUE     = "|cFFFFFFFF",
    MUTED     = "|cFF888888",
    SUCCESS   = "|cFF00FF66",
    WARNING   = "|cFFFFFF00",
    ALERT     = "|cFFFF4444",
    CYAN      = "|cFF00E5FF",
    RESET     = "|r",
}

local CLASS_LIST = {
    "Warrior", "Paladin", "Hunter",
    "Rogue", "Priest", "Shaman",
    "Mage", "Warlock", "Druid",
}

local BLESSINGS = {
    "none", "might", "wisdom", "kings", "salvation", "sanctuary", "light",
}

local BLESSING_LABELS = {
    none = "None",
    might = "Might",
    wisdom = "Wisdom",
    kings = "Kings",
    salvation = "Salvation",
    sanctuary = "Sanctuary",
    light = "Light",
}

local TOTEM_SLOTS = {
    { key = "earth", label = "Earth", options = { "none", "strength", "stoneskin", "tremor", "earthbind", "stoneclaw" } },
    { key = "fire",  label = "Fire",  options = { "none", "searing", "flametongue", "frost_resist", "magma", "fire_nova" } },
    { key = "water", label = "Water", options = { "none", "mana_spring", "healing_stream", "poison_cleanse", "disease_cleanse", "fire_resist" } },
    { key = "air",   label = "Air",   options = { "none", "windfury", "grace", "wrath_of_air", "grounding", "tranquil", "nature_resist" } },
}

local TOTEM_MODES = { "auto", "manual", "pull" }

local CLASS_CHOICES = {
    { key = "aura",      label = "Aura",      options = { "none", "devotion", "retribution", "concentration", "shadow_resist", "frost_resist", "fire_resist", "sanctity" } },
    { key = "aspect",    label = "Aspect",    options = { "none", "hawk", "monkey", "cheetah", "pack", "beast", "wild" } },
    { key = "sting",     label = "Sting",     options = { "none", "serpent", "scorpid", "viper" } },
    { key = "curse",     label = "Curse",     options = { "none", "agony", "elements", "shadow", "recklessness", "tongues", "weakness", "doom" } },
    { key = "pet",       label = "Pet",       options = { "none", "imp", "voidwalker", "succubus", "felhunter", "wolf", "cat", "boar", "owl" } },
    { key = "poison_mh", label = "MH Poison", options = { "none", "instant", "deadly", "crippling", "mind_numbing", "wound" } },
    { key = "poison_oh", label = "OH Poison", options = { "none", "instant", "deadly", "crippling", "mind_numbing", "wound" } },
}

local botStates = {}
local currentKey = nil
local activeSubView = "orders" -- "orders" | "class" | "economy"

local hostPanel, ordersContainer, classContainer, economyContainer
local subViewBtns = {}
local setStatusCallback = nil
local forEachTargetCallback = nil
local blessingBtns = {}
local totemBtns = {}
local totemModeBtn = nil
local choiceBtns = {}
local itemInputBox, priceInputBox
local gridDropDown = nil

local function Trim(s)
    if type(s) ~= "string" then return "" end
    return string.gsub(string.gsub(s, "^%s+", ""), "%s+$", "")
end

local function NormalizeKey(key)
    if key == nil then return nil end
    local s = Trim(tostring(key))
    if s == "" then return nil end
    return string.lower(s)
end

local function NewChoiceState(guid, name)
    local bless = {}
    for i = 1, table.getn(CLASS_LIST) do
        bless[string.lower(CLASS_LIST[i])] = "none"
    end
    return {
        guid = guid and tostring(guid) or nil,
        name = name and tostring(name) or nil,
        blessings = bless,
        totems = {
            earth = "none",
            fire = "none",
            water = "none",
            air = "none",
            mode = "auto",
        },
        choices = {
            aura = "none",
            aspect = "none",
            sting = "none",
            curse = "none",
            pet = "none",
            poison_mh = "none",
            poison_oh = "none",
        },
        updatedAt = nil,
    }
end

local function FindOrCreateState(guid, name)
    local gKey = NormalizeKey(guid)
    local nKey = NormalizeKey(name)
    local st = (gKey and botStates[gKey]) or (nKey and botStates[nKey])
    if not st then
        st = NewChoiceState(guid, name)
    else
        if guid and tostring(guid) ~= "" then st.guid = tostring(guid) end
        if name and tostring(name) ~= "" then st.name = tostring(name) end
    end
    if gKey then botStates[gKey] = st end
    if nKey then botStates[nKey] = st end
    return st
end

local function ActiveState()
    if currentKey and botStates[currentKey] then
        return botStates[currentKey]
    end
    return nil
end

local function ActiveBotName()
    local st = ActiveState()
    if st and st.name and st.name ~= "" then return st.name end
    if st and st.guid and st.guid ~= "" then return st.guid end
    return nil
end

local function SetStatus(msg)
    if setStatusCallback then
        setStatusCallback(msg)
    end
end

local function SendAddonPayload(payload)
    if type(payload) ~= "string" or payload == "" then return end
    payload = string.gsub(payload, "[\r\n]+", " ")
    if string.len(payload) > 250 then
        payload = string.sub(payload, 1, 250)
    end
    if GetNumRaidMembers and GetNumRaidMembers() > 0 then
        SendAddonMessage("AFUI", payload, "RAID")
    elseif GetNumPartyMembers and GetNumPartyMembers() > 0 then
        SendAddonMessage("AFUI", payload, "PARTY")
    elseif IsInGuild and IsInGuild() then
        SendAddonMessage("AFUI", payload, "GUILD")
    elseif SendChatMessage then
        local chatCmd = ".azerothfriend monitor " .. string.gsub(payload, "\t", " ")
        if string.len(chatCmd) > 255 then
            chatCmd = string.sub(chatCmd, 1, 255)
        end
        SendChatMessage(chatCmd, "SAY")
    end
end

local function JsonEsc(s)
    s = tostring(s or "")
    s = string.gsub(s, "\\", "\\\\")
    s = string.gsub(s, "\"", "\\\"")
    return s
end

local function SendBotCmd(cmd)
    if type(cmd) ~= "string" or cmd == "" or not SendChatMessage then return end
    cmd = string.gsub(cmd, "[\r\n]+", " ")
    if string.len(cmd) > 255 then
        cmd = string.sub(cmd, 1, 255)
    end
    SendChatMessage(cmd, "SAY")
end

local function DispatchForTarget(actionBuilder)
    if forEachTargetCallback then
        forEachTargetCallback(function(botName)
            local cmd = actionBuilder(botName)
            if cmd and cmd ~= "" then
                SendBotCmd(cmd)
            end
        end)
        return
    end
    local botName = ActiveBotName()
    if not botName then
        SetStatus(COLORS.ALERT .. "Select a companion in the roster first." .. COLORS.RESET)
        return
    end
    local cmd = actionBuilder(botName)
    if cmd and cmd ~= "" then
        SendBotCmd(cmd)
    end
end

local function SplitLines(text)
    local lines = {}
    if type(text) ~= "string" or text == "" then return lines end
    local pos = 1
    local len = string.len(text)
    while pos <= len do
        local nl = string.find(text, "\n", pos, true)
        if nl then
            table.insert(lines, string.sub(text, pos, nl - 1))
            pos = nl + 1
        else
            table.insert(lines, string.sub(text, pos))
            break
        end
    end
    return lines
end

local function ParsePipeFields(line)
    local fields = {}
    if type(line) ~= "string" or line == "" then return fields end
    local pos = 1
    local len = string.len(line)
    while pos <= len do
        local sep = string.find(line, "|", pos, true)
        local seg
        if sep then
            seg = string.sub(line, pos, sep - 1)
            pos = sep + 1
        else
            seg = string.sub(line, pos)
            pos = len + 1
        end
        local eq = string.find(seg, "=", 1, true)
        if eq then
            local k = string.lower(Trim(string.sub(seg, 1, eq - 1)))
            local v = Trim(string.sub(seg, eq + 1))
            if k ~= "" then fields[k] = v end
        elseif not fields._tag and Trim(seg) ~= "" then
            fields._tag = string.upper(Trim(seg))
        end
    end
    return fields
end

local function FormatOptionLabel(val)
    local s = Trim(tostring(val or "none"))
    if s == "" then s = "none" end
    s = string.gsub(s, "_", " ")
    return string.upper(string.sub(s, 1, 1)) .. string.sub(s, 2)
end

local function StyleSlateBox(frame, alpha)
    if not frame or not frame.SetBackdrop then return end
    frame:SetBackdrop({
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true, tileSize = 10, edgeSize = 10,
        insets = { left = 2, right = 2, top = 2, bottom = 2 },
    })
    frame:SetBackdropColor(0.06, 0.07, 0.10, alpha or 0.62)
    frame:SetBackdropBorderColor(0.38, 0.44, 0.55, 0.85)
end

local function RefreshClassGridsUI()
    if not hostPanel then return end

    for k, btn in pairs(subViewBtns) do
        if k == activeSubView then btn:LockHighlight() else btn:UnlockHighlight() end
    end

    if ordersContainer then
        if activeSubView == "orders" then ordersContainer:Show() else ordersContainer:Hide() end
    end
    if classContainer then
        if activeSubView == "class" then classContainer:Show() else classContainer:Hide() end
    end
    if economyContainer then
        if activeSubView == "economy" then economyContainer:Show() else economyContainer:Hide() end
    end

    local st = ActiveState()
    for i = 1, table.getn(CLASS_LIST) do
        local cls = CLASS_LIST[i]
        local key = string.lower(cls)
        local btn = blessingBtns[key]
        if btn then
            local val = (st and st.blessings and st.blessings[key]) or "none"
            local lbl = BLESSING_LABELS[string.lower(val)] or FormatOptionLabel(val)
            btn:SetText(cls .. ": " .. lbl)
        end
    end

    for i = 1, table.getn(TOTEM_SLOTS) do
        local slotDef = TOTEM_SLOTS[i]
        local btn = totemBtns[slotDef.key]
        if btn then
            local val = (st and st.totems and st.totems[slotDef.key]) or "none"
            btn:SetText(slotDef.label .. ": " .. FormatOptionLabel(val))
        end
    end

    if totemModeBtn then
        local modeVal = (st and st.totems and st.totems.mode) or "auto"
        totemModeBtn:SetText("Mode: " .. FormatOptionLabel(modeVal))
    end

    for i = 1, table.getn(CLASS_CHOICES) do
        local cd = CLASS_CHOICES[i]
        local btn = choiceBtns[cd.key]
        if btn then
            local val = (st and st.choices and st.choices[cd.key]) or "none"
            btn:SetText(cd.label .. ": " .. FormatOptionLabel(val))
        end
    end
end

local function ParseChoices(st, bodyOrLines)
    local lines = (type(bodyOrLines) == "table") and bodyOrLines or SplitLines(bodyOrLines)
    for i = 1, table.getn(lines) do
        local f = ParsePipeFields(lines[i])
        if f._tag == "BLESSING" and f.class then
            st.blessings[string.lower(f.class)] = string.lower(f.blessing or f.value or "none")
        elseif f._tag == "TOTEM" and f.slot then
            local slot = string.lower(f.slot)
            if slot == "mode" then
                st.totems.mode = string.lower(f.value or f.name or "auto")
            else
                st.totems[slot] = string.lower(f.name or f.value or "none")
            end
        elseif f._tag == "CHOICE" and f.key then
            st.choices[string.lower(f.key)] = string.lower(f.value or "none")
        else
            for j = 1, table.getn(CLASS_LIST) do
                local cKey = string.lower(CLASS_LIST[j])
                local bVal = f["bless_" .. cKey]
                if bVal then st.blessings[cKey] = string.lower(bVal) end
            end
            if f.totem_earth then st.totems.earth = string.lower(f.totem_earth) end
            if f.totem_fire then st.totems.fire = string.lower(f.totem_fire) end
            if f.totem_water then st.totems.water = string.lower(f.totem_water) end
            if f.totem_air then st.totems.air = string.lower(f.totem_air) end
            if f.totem_mode then st.totems.mode = string.lower(f.totem_mode) end
            for j = 1, table.getn(CLASS_CHOICES) do
                local ck = CLASS_CHOICES[j].key
                if f[ck] then st.choices[ck] = string.lower(f[ck]) end
            end
        end
    end
    st.updatedAt = GetTime and GetTime() or 0
end

function AFProcessClassGridMessage(message)
    if type(message) ~= "string" then return false end
    local envGuid, envName, envBody = AF_Match(message, "^%[AFBOT (%d+) ([^%]]+)%] (.*)$")
    local raw = envBody or message
    local tag, body = AF_Match(raw, "^%[(FRIEND_[%u_]+)%]%s*(.*)$")
    if tag ~= "FRIEND_CHOICES" then
        return false
    end
    local lines = SplitLines(body)
    local hdr = ParsePipeFields(lines[1] or "")
    local st = FindOrCreateState(envGuid or hdr.guid, envName or hdr.bot)
    if not currentKey then
        currentKey = NormalizeKey(st.guid or st.name)
    end
    ParseChoices(st, lines)
    RefreshClassGridsUI()
    return true
end

local prevProcessExtension = AFProcessExtension
function AFProcessExtension(message)
    if AFProcessClassGridMessage(message) then
        return true
    end
    if prevProcessExtension then
        return prevProcessExtension(message)
    end
    return false
end

function AFRequestCompanionChoices(guidOrName)
    local st = ActiveState()
    local target = guidOrName or (st and (st.guid or st.name))
    if not target then return false end
    if tonumber(target) then
        SendAddonPayload("CHOICES\t" .. tostring(tonumber(target)))
        return true
    elseif SendChatMessage then
        SendBotCmd(".azerothfriend choices " .. tostring(target))
        return true
    end
    return false
end

function AFSelectClassGridBot(guid, name)
    currentKey = nil
    if guid or name then
        local st = FindOrCreateState(guid, name)
        currentKey = NormalizeKey(st.guid or st.name)
    end
    RefreshClassGridsUI()
end

local function OpenOptionDropDown(title, options, currentVal, onPick)
    if not gridDropDown then
        gridDropDown = CreateFrame("Frame", "AzerothFriendClassGridDropDown", UIParent, "UIDropDownMenuTemplate")
    end
    UIDropDownMenu_Initialize(gridDropDown, function(level)
        local lvl = level or 1
        UIDropDownMenu_AddButton({ text = title, isTitle = 1, notCheckable = 1 }, lvl)
        for i = 1, table.getn(options) do
            local opt = options[i]
            UIDropDownMenu_AddButton({
                text = FormatOptionLabel(opt),
                checked = (string.lower(tostring(currentVal or "")) == string.lower(opt)) and 1 or nil,
                func = function()
                    onPick(opt)
                end,
            }, lvl)
        end
    end, "MENU")
    ToggleDropDownMenu(1, nil, gridDropDown, "cursor", 0, 0)
end

local function CycleBlessing(classKey, reverse)
    local st = FindOrCreateState(nil, ActiveBotName() or "default")
    if not currentKey then currentKey = NormalizeKey(st.name) end
    local cur = string.lower(st.blessings[classKey] or "none")
    local idx = 1
    local count = table.getn(BLESSINGS)
    for i = 1, count do
        if BLESSINGS[i] == cur then
            idx = i
            break
        end
    end
    if reverse then
        idx = idx - 1
        if idx < 1 then idx = count end
    else
        idx = idx + 1
        if idx > count then idx = 1 end
    end
    local nextVal = BLESSINGS[idx]
    st.blessings[classKey] = nextVal
    RefreshClassGridsUI()
    DispatchForTarget(function(botName)
        return string.format(".azerothfriend run %s blessing_assign {\"target\":\"%s\",\"blessing\":\"%s\"}",
            botName, JsonEsc(classKey), JsonEsc(nextVal))
    end)
    SetStatus(COLORS.SUCCESS .. "Blessing [" .. FormatOptionLabel(classKey) .. "] -> " .. FormatOptionLabel(nextVal) .. "." .. COLORS.RESET)
end

local function BuildClassView(parent)
    classContainer = CreateFrame("Frame", "AzerothFriendPartyClassView", parent)
    classContainer:SetPoint("TOPLEFT", parent, "TOPLEFT", 8, -70)
    classContainer:SetPoint("BOTTOMRIGHT", parent, "BOTTOMRIGHT", -8, 8)
    classContainer:Hide()

    -- 1. Paladin Blessing Grid
    local blessHdr = classContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    blessHdr:SetPoint("TOPLEFT", classContainer, "TOPLEFT", 2, -2)
    blessHdr:SetText(COLORS.SUBHEADER .. "Paladin Blessing Grid (Left/Right-Click to cycle):" .. COLORS.RESET)

    local cellW = 158
    local cellH = 20
    local firstCell = nil
    for i = 1, table.getn(CLASS_LIST) do
        local cls = CLASS_LIST[i]
        local cKey = string.lower(cls)
        local row = math.floor((i - 1) / 3)
        local col = (i - 1) - row * 3
        local btn = CreateFrame("Button", "AzerothFriendBlessCell_" .. cls, classContainer, "UIPanelButtonTemplate")
        AF_SetSize(btn, cellW, cellH)
        btn:SetPoint("TOPLEFT", blessHdr, "BOTTOMLEFT", col * (cellW + 4), -4 - row * (cellH + 2))
        btn:RegisterForClicks("LeftButtonUp", "RightButtonUp")
        btn:SetText(cls .. ": None")
        btn:SetScript("OnClick", function()
            CycleBlessing(cKey, arg1 == "RightButton")
        end)
        blessingBtns[cKey] = btn
        if i == 1 then firstCell = btn end
    end

    local blessActionY = -4 - 3 * (cellH + 2) - 4
    local autoBlessBtn = CreateFrame("Button", nil, classContainer, "UIPanelButtonTemplate")
    AF_SetSize(autoBlessBtn, 96, 20)
    autoBlessBtn:SetPoint("TOPLEFT", blessHdr, "BOTTOMLEFT", 0, blessActionY)
    autoBlessBtn:SetText("Auto Assign")
    autoBlessBtn:SetScript("OnClick", function()
        DispatchForTarget(function(botName)
            return string.format(".azerothfriend run %s blessing_assign {\"target\":\"all\",\"blessing\":\"auto\"}", botName)
        end)
        SetStatus(COLORS.SUCCESS .. "Dispatched Paladin Blessings: Auto Assign." .. COLORS.RESET)
    end)

    local clearBlessBtn = CreateFrame("Button", nil, classContainer, "UIPanelButtonTemplate")
    AF_SetSize(clearBlessBtn, 84, 20)
    clearBlessBtn:SetPoint("LEFT", autoBlessBtn, "RIGHT", 4, 0)
    clearBlessBtn:SetText("Clear All")
    clearBlessBtn:SetScript("OnClick", function()
        local st = ActiveState()
        if st and st.blessings then
            for i = 1, table.getn(CLASS_LIST) do
                st.blessings[string.lower(CLASS_LIST[i])] = "none"
            end
            RefreshClassGridsUI()
        end
        DispatchForTarget(function(botName)
            return string.format(".azerothfriend run %s blessing_assign {\"target\":\"all\",\"blessing\":\"none\"}", botName)
        end)
        SetStatus(COLORS.WARNING .. "Cleared Paladin Blessing assignments." .. COLORS.RESET)
    end)

    local targetBlessBtn = CreateFrame("Button", nil, classContainer, "UIPanelButtonTemplate")
    AF_SetSize(targetBlessBtn, 146, 20)
    targetBlessBtn:SetPoint("LEFT", clearBlessBtn, "RIGHT", 4, 0)
    targetBlessBtn:SetText("Assign Target Player")
    targetBlessBtn:SetScript("OnClick", function()
        local tName = UnitExists and UnitExists("target") and UnitName("target") or nil
        if not tName or tName == "" then
            SetStatus(COLORS.ALERT .. "Target a player first to assign a blessing." .. COLORS.RESET)
            return
        end
        DispatchForTarget(function(botName)
            return string.format(".azerothfriend run %s blessing_assign {\"target\":\"%s\",\"blessing\":\"auto\"}",
                botName, JsonEsc(tName))
        end)
        SetStatus(COLORS.SUCCESS .. "Assigned blessing for target player " .. tName .. "." .. COLORS.RESET)
    end)

    -- 2. Shaman Totem Picker & Presets
    local totemHdr = classContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    totemHdr:SetPoint("TOPLEFT", autoBlessBtn, "BOTTOMLEFT", 0, -10)
    totemHdr:SetText(COLORS.SUBHEADER .. "Shaman Totem Picker & Presets:" .. COLORS.RESET)

    local prevTotem = nil
    for i = 1, table.getn(TOTEM_SLOTS) do
        local sDef = TOTEM_SLOTS[i]
        local tb = CreateFrame("Button", "AzerothFriendTotemBtn_" .. sDef.key, classContainer, "UIPanelButtonTemplate")
        AF_SetSize(tb, 84, 20)
        if not prevTotem then
            tb:SetPoint("TOPLEFT", totemHdr, "BOTTOMLEFT", 0, -4)
        else
            tb:SetPoint("LEFT", prevTotem, "RIGHT", 4, 0)
        end
        tb:SetText(sDef.label .. ": None")
        tb:SetScript("OnClick", function()
            local st = FindOrCreateState(nil, ActiveBotName() or "default")
            local cur = (st.totems and st.totems[sDef.key]) or "none"
            OpenOptionDropDown(sDef.label .. " Totem", sDef.options, cur, function(picked)
                st.totems[sDef.key] = picked
                RefreshClassGridsUI()
                DispatchForTarget(function(botName)
                    return string.format(".azerothfriend run %s totem_preset {\"slot\":\"%s\",\"value\":\"%s\"}",
                        botName, JsonEsc(sDef.key), JsonEsc(picked))
                end)
                SetStatus(COLORS.SUCCESS .. "Totem [" .. sDef.label .. "] -> " .. FormatOptionLabel(picked) .. "." .. COLORS.RESET)
            end)
        end)
        totemBtns[sDef.key] = tb
        prevTotem = tb
    end

    totemModeBtn = CreateFrame("Button", "AzerothFriendTotemModeBtn", classContainer, "UIPanelButtonTemplate")
    AF_SetSize(totemModeBtn, 86, 20)
    totemModeBtn:SetPoint("LEFT", prevTotem, "RIGHT", 4, 0)
    totemModeBtn:SetText("Mode: Auto")
    totemModeBtn:SetScript("OnClick", function()
        local st = FindOrCreateState(nil, ActiveBotName() or "default")
        local cur = (st.totems and st.totems.mode) or "auto"
        OpenOptionDropDown("Totem Drop Mode", TOTEM_MODES, cur, function(picked)
            st.totems.mode = picked
            RefreshClassGridsUI()
            DispatchForTarget(function(botName)
                return string.format(".azerothfriend run %s totem_preset {\"slot\":\"mode\",\"value\":\"%s\"}",
                    botName, JsonEsc(picked))
            end)
            SetStatus(COLORS.CYAN .. "Totem Drop Mode -> " .. FormatOptionLabel(picked) .. "." .. COLORS.RESET)
        end)
    end)

    local dropNowBtn = CreateFrame("Button", nil, classContainer, "UIPanelButtonTemplate")
    AF_SetSize(dropNowBtn, 64, 20)
    dropNowBtn:SetPoint("LEFT", totemModeBtn, "RIGHT", 4, 0)
    dropNowBtn:SetText("Drop Now")
    dropNowBtn:SetScript("OnClick", function()
        DispatchForTarget(function(botName)
            return string.format(".azerothfriend run %s totem_preset {\"slot\":\"drop\",\"value\":\"now\"}", botName)
        end)
        SetStatus(COLORS.SUCCESS .. "Dispatched Shaman Totem Drop Now." .. COLORS.RESET)
    end)

    local presets = { "melee", "caster", "heal", "auto" }
    local prevPreset = nil
    for i = 1, table.getn(presets) do
        local pKey = presets[i]
        local pb = CreateFrame("Button", nil, classContainer, "UIPanelButtonTemplate")
        AF_SetSize(pb, 84, 20)
        if not prevPreset then
            pb:SetPoint("TOPLEFT", totemBtns["earth"], "BOTTOMLEFT", 0, -4)
        else
            pb:SetPoint("LEFT", prevPreset, "RIGHT", 4, 0)
        end
        pb:SetText("Preset: " .. FormatOptionLabel(pKey))
        pb:SetScript("OnClick", function()
            DispatchForTarget(function(botName)
                return string.format(".azerothfriend run %s totem_preset {\"slot\":\"preset\",\"value\":\"%s\"}",
                    botName, JsonEsc(pKey))
            end)
            SetStatus(COLORS.SUCCESS .. "Applied Shaman Totem Preset: " .. FormatOptionLabel(pKey) .. "." .. COLORS.RESET)
        end)
        prevPreset = pb
    end

    -- 3. Class Choices Dropdowns
    local choiceHdr = classContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    choiceHdr:SetPoint("TOPLEFT", totemBtns["earth"], "BOTTOMLEFT", 0, -34)
    choiceHdr:SetText(COLORS.SUBHEADER .. "Class Choices:" .. COLORS.RESET)

    local cW = 118
    local cH = 20
    for i = 1, table.getn(CLASS_CHOICES) do
        local cd = CLASS_CHOICES[i]
        local row = math.floor((i - 1) / 4)
        local col = (i - 1) - row * 4
        local cb = CreateFrame("Button", "AzerothFriendChoiceBtn_" .. cd.key, classContainer, "UIPanelButtonTemplate")
        AF_SetSize(cb, cW, cH)
        cb:SetPoint("TOPLEFT", choiceHdr, "BOTTOMLEFT", col * (cW + 4), -4 - row * (cH + 4))
        cb:SetText(cd.label .. ": None")
        cb:SetScript("OnClick", function()
            local st = FindOrCreateState(nil, ActiveBotName() or "default")
            local cur = (st.choices and st.choices[cd.key]) or "none"
            OpenOptionDropDown(cd.label, cd.options, cur, function(picked)
                st.choices[cd.key] = picked
                RefreshClassGridsUI()
                DispatchForTarget(function(botName)
                    return string.format(".azerothfriend run %s class_choice {\"kind\":\"%s\",\"value\":\"%s\"}",
                        botName, JsonEsc(cd.key), JsonEsc(picked))
                end)
                SetStatus(COLORS.SUCCESS .. cd.label .. " -> " .. FormatOptionLabel(picked) .. "." .. COLORS.RESET)
            end)
        end)
        choiceBtns[cd.key] = cb
    end
end

local function CreateSlateEditBox(name, parent, width, height)
    local eb = CreateFrame("EditBox", name, parent)
    AF_SetSize(eb, width, height)
    eb:SetAutoFocus(false)
    eb:SetFontObject(GameFontHighlightSmall)
    if eb.SetTextInsets then eb:SetTextInsets(6, 6, 2, 2) end
    StyleSlateBox(eb, 0.72)
    eb:SetScript("OnEscapePressed", function() this:ClearFocus() end)
    eb:SetScript("OnEnterPressed", function() this:ClearFocus() end)
    return eb
end

local function BuildEconomyView(parent)
    economyContainer = CreateFrame("Frame", "AzerothFriendPartyEconomyView", parent)
    economyContainer:SetPoint("TOPLEFT", parent, "TOPLEFT", 8, -70)
    economyContainer:SetPoint("BOTTOMRIGHT", parent, "BOTTOMRIGHT", -8, 8)
    economyContainer:Hide()

    local quickHdr = economyContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    quickHdr:SetPoint("TOPLEFT", economyContainer, "TOPLEFT", 2, -2)
    quickHdr:SetText(COLORS.SUBHEADER .. "Quick Economy & Errands:" .. COLORS.RESET)

    local quickDefs = {
        { label = "Visit Bank", fn = function()
            DispatchForTarget(function(n) return ".azerothfriend run " .. n .. " bank" end)
            SetStatus(COLORS.SUCCESS .. "Dispatched Visit Bank errand." .. COLORS.RESET)
        end },
        { label = "Check Mail", fn = function()
            DispatchForTarget(function(n) return ".azerothfriend run " .. n .. " mail" end)
            SetStatus(COLORS.SUCCESS .. "Dispatched Check Mail errand." .. COLORS.RESET)
        end },
        { label = "Take All Mail", fn = function()
            DispatchForTarget(function(n) return ".azerothfriend run " .. n .. " mail take" end)
            SetStatus(COLORS.SUCCESS .. "Dispatched Take All Mail." .. COLORS.RESET)
        end },
        { label = "Crafting Panel", fn = function()
            if AFShowInspector then AFShowInspector("craft") end
        end },
        { label = "Repair", fn = function()
            DispatchForTarget(function(n) return ".azerothfriend run " .. n .. " repair" end)
            SetStatus(COLORS.SUCCESS .. "Dispatched Repair errand." .. COLORS.RESET)
        end },
        { label = "Sell Junk Preview", fn = function()
            DispatchForTarget(function(n) return ".azerothfriend run " .. n .. " sell_junk_preview" end)
            SetStatus(COLORS.CYAN .. "Requested Sell Junk Preview." .. COLORS.RESET)
        end },
        { label = "Cancel Errands", fn = function()
            DispatchForTarget(function(n) return ".azerothfriend cancel " .. n end)
            SetStatus(COLORS.WARNING .. "Cancelled pending errands." .. COLORS.RESET)
        end },
    }

    local row1Start = nil
    local prevQ = nil
    for i = 1, table.getn(quickDefs) do
        local qd = quickDefs[i]
        local qb = CreateFrame("Button", nil, economyContainer, "UIPanelButtonTemplate")
        AF_SetSize(qb, 126, 22)
        if i == 1 then
            qb:SetPoint("TOPLEFT", quickHdr, "BOTTOMLEFT", 0, -6)
            row1Start = qb
        elseif i == 5 then
            qb:SetPoint("TOPLEFT", row1Start, "BOTTOMLEFT", 0, -6)
        else
            qb:SetPoint("LEFT", prevQ, "RIGHT", 6, 0)
        end
        qb:SetText(qd.label)
        qb:SetScript("OnClick", qd.fn)
        prevQ = qb
    end

    local inputHdr = economyContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    inputHdr:SetPoint("TOPLEFT", row1Start, "BOTTOMLEFT", 0, -44)
    inputHdr:SetText(COLORS.SUBHEADER .. "Item / Gold & Auction Actions:" .. COLORS.RESET)

    local itemLbl = economyContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    itemLbl:SetPoint("TOPLEFT", inputHdr, "BOTTOMLEFT", 0, -8)
    itemLbl:SetText(COLORS.LABEL .. "Item / Gold:" .. COLORS.RESET)

    itemInputBox = CreateSlateEditBox("AzerothFriendEconomyItemInput", economyContainer, 210, 22)
    itemInputBox:SetPoint("LEFT", itemLbl, "RIGHT", 6, 0)

    local priceLbl = economyContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    priceLbl:SetPoint("LEFT", itemInputBox, "RIGHT", 12, 0)
    priceLbl:SetText(COLORS.LABEL .. "Price (copper):" .. COLORS.RESET)

    priceInputBox = CreateSlateEditBox("AzerothFriendEconomyPriceInput", economyContainer, 110, 22)
    priceInputBox:SetPoint("LEFT", priceLbl, "RIGHT", 6, 0)

    local function GetItemArg()
        return Trim(itemInputBox and itemInputBox:GetText() or "")
    end
    local function GetPriceArg()
        return Trim(priceInputBox and priceInputBox:GetText() or "")
    end

    local itemActions = {
        { label = "Bank Deposit", fn = function()
            local item = GetItemArg()
            if item == "" then SetStatus(COLORS.ALERT .. "Enter an item name/ID first." .. COLORS.RESET) return end
            DispatchForTarget(function(n) return ".azerothfriend run " .. n .. " bank deposit " .. item end)
            SetStatus(COLORS.SUCCESS .. "Bank Deposit: " .. item .. COLORS.RESET)
        end },
        { label = "Bank Withdraw", fn = function()
            local item = GetItemArg()
            if item == "" then SetStatus(COLORS.ALERT .. "Enter an item name/ID first." .. COLORS.RESET) return end
            DispatchForTarget(function(n) return ".azerothfriend run " .. n .. " bank withdraw " .. item end)
            SetStatus(COLORS.SUCCESS .. "Bank Withdraw: " .. item .. COLORS.RESET)
        end },
        { label = "Guild Bank Deposit", fn = function()
            local item = GetItemArg()
            if item == "" then SetStatus(COLORS.ALERT .. "Enter an item name/ID first." .. COLORS.RESET) return end
            DispatchForTarget(function(n) return ".azerothfriend run " .. n .. " guild_bank deposit " .. item end)
            SetStatus(COLORS.SUCCESS .. "Guild Bank Deposit: " .. item .. COLORS.RESET)
        end },
        { label = "Mail Send", fn = function()
            local item = GetItemArg()
            if item == "" then SetStatus(COLORS.ALERT .. "Enter an item or gold amount first." .. COLORS.RESET) return end
            DispatchForTarget(function(n) return ".azerothfriend run " .. n .. " send_mail " .. item end)
            SetStatus(COLORS.SUCCESS .. "Mail Send: " .. item .. COLORS.RESET)
        end },
        { label = "AH Sell", fn = function()
            local item = GetItemArg()
            local price = GetPriceArg()
            if item == "" or price == "" then
                SetStatus(COLORS.ALERT .. "Enter both Item and Price (copper) for AH Sell." .. COLORS.RESET)
                return
            end
            DispatchForTarget(function(n)
                return string.format(".azerothfriend run %s auction_sell {\"item\":\"%s\",\"price\":\"%s\"}",
                    n, JsonEsc(item), JsonEsc(price))
            end)
            SetStatus(COLORS.SUCCESS .. "AH Sell: " .. item .. " @ " .. price .. "c" .. COLORS.RESET)
        end },
    }

    local prevA = nil
    local rowA1 = nil
    for i = 1, table.getn(itemActions) do
        local ad = itemActions[i]
        local ab = CreateFrame("Button", nil, economyContainer, "UIPanelButtonTemplate")
        AF_SetSize(ab, 122, 22)
        if i == 1 then
            ab:SetPoint("TOPLEFT", itemLbl, "BOTTOMLEFT", 0, -12)
            rowA1 = ab
        elseif i == 4 then
            ab:SetPoint("TOPLEFT", rowA1, "BOTTOMLEFT", 0, -6)
        else
            ab:SetPoint("LEFT", prevA, "RIGHT", 4, 0)
        end
        ab:SetText(ad.label)
        ab:SetScript("OnClick", ad.fn)
        prevA = ab
    end
end

function AFMountClassGrids(panel, setStatusFn, forEachTargetFn, ordersFrame)
    if not panel then return end
    hostPanel = panel
    setStatusCallback = setStatusFn
    forEachTargetCallback = forEachTargetFn
    ordersContainer = ordersFrame

    local barDefs = {
        { key = "orders",  label = "Orders & Upkeep",   w = 116 },
        { key = "class",   label = "Class & Buffs",     w = 100 },
        { key = "economy", label = "Economy & Errands", w = 122 },
    }
    local prevBar = nil
    for i = 1, table.getn(barDefs) do
        local bd = barDefs[i]
        local b = CreateFrame("Button", "AzerothFriendPartySubTab_" .. bd.key, panel, "UIPanelButtonTemplate")
        AF_SetSize(b, bd.w, 22)
        if not prevBar then
            b:SetPoint("TOPLEFT", panel, "TOPLEFT", 10, -44)
        else
            b:SetPoint("LEFT", prevBar, "RIGHT", 4, 0)
        end
        b:SetText(bd.label)
        b:SetScript("OnClick", function()
            activeSubView = bd.key
            RefreshClassGridsUI()
            if bd.key == "class" then
                AFRequestCompanionChoices()
            end
        end)
        subViewBtns[bd.key] = b
        prevBar = b
    end

    local syncChoicesBtn = CreateFrame("Button", "AzerothFriendPartySyncChoicesBtn", panel, "UIPanelButtonTemplate")
    AF_SetSize(syncChoicesBtn, 106, 22)
    syncChoicesBtn:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -10, -44)
    syncChoicesBtn:SetText("Refresh Choices")
    syncChoicesBtn:SetScript("OnClick", function()
        AFRequestCompanionChoices()
        SetStatus(COLORS.CYAN .. "Requested companion class/buff choices." .. COLORS.RESET)
    end)

    BuildClassView(panel)
    BuildEconomyView(panel)
    RefreshClassGridsUI()
end
