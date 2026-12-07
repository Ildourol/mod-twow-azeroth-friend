-- ============================================================================
-- AzerothFriendInspector.lua
-- AF-B02: Action results (requested/rejected/dispatched/completed + reasons)
--         & non-secret native provider diagnostics.
-- AF-B03: Interactive companion gear (19 slots), paginated bags, and
--         crafting inspector with context menus and tooltips.
-- Vanilla Lua 5.0 / Interface 11200 (Turtle WoW 1.18.1). Pure 7-bit ASCII.
-- ============================================================================

local DEFAULT_BAG_PAGE_SIZE = 16
local MAX_BAG_PAGE_SIZE = 24
local MAX_ROW_POOL = 24
local MAX_EVENT_HISTORY = 16

local QUALITY_COLORS = {
    [0] = "|cFF9D9D9D", -- Poor
    [1] = "|cFFFFFFFF", -- Common
    [2] = "|cFF1EFF00", -- Uncommon
    [3] = "|cFF0070DD", -- Rare
    [4] = "|cFFA335EE", -- Epic
    [5] = "|cFFFF8000", -- Legendary
    [6] = "|cFFE6CC80", -- Artifact
}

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
    ORANGE    = "|cFFFF8800",
    RESET     = "|r",
}

local botStates = {}
local currentKey = nil
local activeMode = "gear" -- "diag" | "gear" | "bags" | "craft"

local inspectorFrame, statusText, bodyText, scrollFrame, scrollChild
local modeButtons = {}
local prevPageBtn, nextPageBtn, pageLabelText, refreshBtn
local craftBar, craftStatusText, cancelCraftBtn
local rowPool = {}
local inspectorDropDown = nil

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

local function IsBoPBind(bindVal)
    local b = string.lower(Trim(tostring(bindVal or "")))
    return b == "1" or b == "bop" or b == "pickup" or b == "soulbound" or b == "bind_on_pickup"
end

local function FormatBindTag(bindVal)
    local b = string.lower(Trim(tostring(bindVal or "")))
    if b == "1" or b == "bop" or b == "pickup" or b == "soulbound" or b == "bind_on_pickup" then
        return "BoP"
    elseif b == "2" or b == "boe" or b == "equip" or b == "bind_on_equip" then
        return "BoE"
    elseif b == "3" or b == "bou" or b == "use" or b == "bind_on_use" then
        return "BoU"
    elseif b == "4" or b == "quest" then
        return "Quest"
    end
    return ""
end

local function FormatCopper(copper)
    local c = math.floor(tonumber(copper) or 0)
    if c <= 0 then return "0c" end
    local g = math.floor(c / 10000)
    local rem = math.mod(c, 10000)
    local s = math.floor(rem / 100)
    local cp = math.mod(rem, 100)
    local parts = {}
    if g > 0 then table.insert(parts, tostring(g) .. "g") end
    if s > 0 then table.insert(parts, tostring(s) .. "s") end
    if cp > 0 or table.getn(parts) == 0 then table.insert(parts, tostring(cp) .. "c") end
    return table.concat(parts, " ")
end

local function NewBotState(guid, name)
    return {
        guid = guid and tostring(guid) or nil,
        name = name and tostring(name) or nil,
        native = {
            running = false,
            eligible = 0,
            scheduled = 0,
            valid = 0,
            failed = 0,
        },
        counts = {
            requested = 0,
            rejected = 0,
            dispatched = 0,
            completed = 0,
            exec_failed = 0,
            interrupted = 0,
        },
        events = {},
        lastEventSeq = 0,
        gear = {
            equipped = 0,
            broken = 0,
            durability = 100,
            slots = {},
            updatedAt = nil,
        },
        bags = {
            page = 1,
            pages = 1,
            pageSize = DEFAULT_BAG_PAGE_SIZE,
            totalSlots = 0,
            freeSlots = 0,
            containers = {},
            items = {},
            updatedAt = nil,
        },
        craft = {
            active = false,
            spellId = 0,
            recipeName = "",
            done = 0,
            total = 0,
            professions = {},
            recipes = {},
            page = 1,
            pages = 1,
            updatedAt = nil,
        },
        lastError = nil,
    }
end

local function FindOrCreateState(guid, name)
    local gKey = NormalizeKey(guid)
    local nKey = NormalizeKey(name)
    local st = (gKey and botStates[gKey]) or (nKey and botStates[nKey])
    if not st then
        st = NewBotState(guid, name)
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

local function SplitLines(text)
    local lines = {}
    if type(text) ~= "string" or text == "" then
        return lines
    end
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
    if type(line) ~= "string" or line == "" then
        return fields
    end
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
            local v = string.sub(seg, eq + 1)
            if k ~= "" then
                fields[k] = v
            end
        else
            local colon = string.find(seg, ":", 1, true)
            if colon then
                local k = string.lower(Trim(string.sub(seg, 1, colon - 1)))
                local v = Trim(string.sub(seg, colon + 1))
                if k ~= "" then
                    fields[k] = v
                end
            elseif not fields._tag and Trim(seg) ~= "" then
                fields._tag = string.upper(Trim(seg))
            end
        end
    end
    return fields
end

local function ClassifyStage(stage, kind, outcomeCode, reason)
    local s = string.lower(tostring(stage or ""))
    if s == "requested" or s == "rejected" or s == "dispatched" or s == "completed" or s == "failed" or s == "interrupted" then
        return s
    end
    local k = string.lower(tostring(kind or ""))
    local code = string.lower(tostring(outcomeCode or ""))
    local r = string.lower(tostring(reason or ""))
    if k == "plan_claimed" then return "requested" end
    if k == "plan_step_started" then return "dispatched" end
    if k == "plan_step_completed" then return "completed" end
    if string.find(code, "^rejected_") or string.find(r, "^rejected:") then
        return "rejected"
    end
    if k == "plan_step_failed" then return "failed" end
    if k == "plan_interrupted" then return "interrupted" end
    return "other"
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

local function SendBotRunCommand(botName, action, argStr)
    if not botName or botName == "" or not SendChatMessage then return false end
    local cmd = ".azerothfriend run " .. tostring(botName) .. " " .. tostring(action)
    if argStr and argStr ~= "" then
        cmd = cmd .. " " .. tostring(argStr)
    end
    cmd = string.gsub(cmd, "[\r\n]+", " ")
    if string.len(cmd) > 255 then
        cmd = string.sub(cmd, 1, 255)
    end
    SendChatMessage(cmd, "SAY")
    return true
end

local function ClampPageSize(pageSize)
    local n = tonumber(pageSize) or DEFAULT_BAG_PAGE_SIZE
    n = math.floor(n)
    if n < 1 then n = 1 end
    if n > MAX_BAG_PAGE_SIZE then n = MAX_BAG_PAGE_SIZE end
    return n
end

local function ClampPage(page, totalPages)
    local p = tonumber(page) or 1
    p = math.floor(p)
    local tp = tonumber(totalPages) or 1
    if tp < 1 then tp = 1 end
    if p < 1 then p = 1 end
    if p > tp then p = tp end
    return p
end

local function StageBadge(stage)
    if stage == "requested" then
        return COLORS.WARNING .. "[REQUESTED]" .. COLORS.RESET
    elseif stage == "rejected" then
        return COLORS.ALERT .. "[REJECTED]" .. COLORS.RESET
    elseif stage == "dispatched" then
        return COLORS.CYAN .. "[DISPATCHED]" .. COLORS.RESET
    elseif stage == "completed" then
        return COLORS.SUCCESS .. "[COMPLETED]" .. COLORS.RESET
    elseif stage == "failed" then
        return COLORS.ALERT .. "[FAILED]" .. COLORS.RESET
    elseif stage == "interrupted" then
        return COLORS.ORANGE .. "[INTERRUPTED]" .. COLORS.RESET
    end
    return COLORS.MUTED .. "[" .. string.upper(tostring(stage or "EVENT")) .. "]" .. COLORS.RESET
end

local function QualityColoredName(name, quality)
    local q = tonumber(quality) or 1
    local col = QUALITY_COLORS[q] or COLORS.VALUE
    return col .. tostring(name or "Unknown") .. COLORS.RESET
end

StaticPopupDialogs["AZEROTHFRIEND_AH_SELL"] = {
    text = "Sell %s on Auction House.\nEnter buyout price in copper:",
    button1 = "List Auction",
    button2 = CANCEL,
    hasEditBox = 1,
    maxLetters = 16,
    OnShow = function()
        local eb = getglobal(this:GetName() .. "EditBox")
        if eb then
            local data = this.data
            local def = (type(data) == "table" and data.defaultPrice) and tostring(data.defaultPrice) or ""
            eb:SetText(def)
            eb:SetFocus()
        end
    end,
    OnAccept = function()
        local parent = this:GetParent()
        local data = parent and parent.data or nil
        local eb = parent and getglobal(parent:GetName() .. "EditBox") or nil
        local price = eb and Trim(eb:GetText() or "") or ""
        if type(data) == "table" and data.botName and data.itemEntry and price ~= "" then
            SendBotRunCommand(data.botName, "ah_sell", tostring(data.itemEntry) .. "," .. price)
        end
    end,
    EditBoxOnEnterPressed = function()
        local parent = this:GetParent()
        local data = parent and parent.data or nil
        local price = Trim(this:GetText() or "")
        if type(data) == "table" and data.botName and data.itemEntry and price ~= "" then
            SendBotRunCommand(data.botName, "ah_sell", tostring(data.itemEntry) .. "," .. price)
        end
        if parent then parent:Hide() end
    end,
    EditBoxOnEscapePressed = function()
        local parent = this:GetParent()
        if parent then parent:Hide() end
    end,
    timeout = 0,
    whileDead = 1,
    hideOnEscape = 1,
}

StaticPopupDialogs["AZEROTHFRIEND_CONFIRM_DESTROY"] = {
    text = "Destroy %s from companion bags?\n\nThis cannot be undone.",
    button1 = YES,
    button2 = NO,
    OnAccept = function()
        local parent = this:GetParent()
        local data = parent and parent.data or nil
        if type(data) == "table" and data.botName and data.itemEntry then
            SendBotRunCommand(data.botName, "destroy_item", tostring(data.itemEntry))
        end
    end,
    timeout = 0,
    whileDead = 1,
    hideOnEscape = 1,
}

function AFFormatActionResultsText(botKey)
    local st = botKey and botStates[NormalizeKey(botKey)] or ActiveState()
    if not st then
        return COLORS.MUTED .. "Select a companion to inspect recent action results." .. COLORS.RESET
    end

    local out = {}
    table.insert(out, COLORS.SUBHEADER .. "Recent Action Lifecycle Results:" .. COLORS.RESET)
    table.insert(out, string.format(
        "%sRequested:%s %d  |  %sRejected:%s %d  |  %sDispatched:%s %d  |  %sCompleted:%s %d  |  %sFailed:%s %d  |  %sInterrupted:%s %d",
        COLORS.WARNING, COLORS.RESET, st.counts.requested or 0,
        COLORS.ALERT, COLORS.RESET, st.counts.rejected or 0,
        COLORS.CYAN, COLORS.RESET, st.counts.dispatched or 0,
        COLORS.SUCCESS, COLORS.RESET, st.counts.completed or 0,
        COLORS.ALERT, COLORS.RESET, st.counts.exec_failed or 0,
        COLORS.ORANGE, COLORS.RESET, st.counts.interrupted or 0
    ))

    local count = table.getn(st.events)
    if count == 0 then
        table.insert(out, COLORS.MUTED .. "  No lifecycle events recorded yet for this companion." .. COLORS.RESET)
        return table.concat(out, "\n")
    end

    for i = count, 1, -1 do
        local ev = st.events[i]
        local seqTag = (ev.seq and ev.seq > 0) and ("#" .. tostring(ev.seq) .. " ") or ""
        local act = (ev.action and ev.action ~= "") and tostring(ev.action) or "none"
        local planTag = (ev.plan and ev.plan ~= "")
            and (" (plan " .. tostring(ev.plan) .. ":" .. tostring(ev.step or 0) .. "/" .. tostring(ev.total or 1) .. ")")
            or ""
        local codeTag = (ev.code and ev.code ~= "") and (" [" .. tostring(ev.code) .. "]") or ""
        local reasonText = (ev.reason and ev.reason ~= "") and tostring(ev.reason) or (ev.code or ev.kind or "no reason")
        table.insert(out,
            COLORS.MUTED .. "  " .. seqTag .. COLORS.RESET ..
            StageBadge(ev.stage) .. " " ..
            COLORS.VALUE .. act .. COLORS.RESET ..
            COLORS.MUTED .. planTag .. codeTag .. " - " .. reasonText .. COLORS.RESET)
    end
    return table.concat(out, "\n")
end

function AFFormatPlannerDiagnosticsText(botKey, countersOnly)
    local st = botKey and botStates[NormalizeKey(botKey)] or ActiveState()
    if not st then
        return COLORS.MUTED .. "Select a companion to inspect planner diagnostics." .. COLORS.RESET
    end

    local out = {}
    table.insert(out, COLORS.HEADER .. (countersOnly and "Planner Diagnostics: " or "Planner Diagnostics & Action Results: ") .. tostring(st.name or st.guid or "Companion") .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. string.rep("-", 52) .. COLORS.RESET)

    local n = st.native or {}
    local runText = n.running and (COLORS.SUCCESS .. "RUNNING" .. COLORS.RESET) or (COLORS.MUTED .. "STOPPED" .. COLORS.RESET)
    table.insert(out, COLORS.SUBHEADER .. "Native Planner Counters (No Secrets):" .. COLORS.RESET)
    table.insert(out, string.format(
        "  Provider: %s  |  Eligible Bots: %s%d%s",
        runText, COLORS.VALUE, tonumber(n.eligible) or 0, COLORS.RESET))
    table.insert(out, string.format(
        "  Scheduled: %s%d%s  |  Valid: %s%d%s  |  Failed: %s%d%s",
        COLORS.CYAN, tonumber(n.scheduled) or 0, COLORS.RESET,
        COLORS.SUCCESS, tonumber(n.valid) or 0, COLORS.RESET,
        COLORS.ALERT, tonumber(n.failed) or 0, COLORS.RESET))

    if not countersOnly then
        table.insert(out, "")
        table.insert(out, AFFormatActionResultsText(botKey or st.guid or st.name))
    end
    return table.concat(out, "\n")
end

function AFFormatGearText(botKey, summaryOnly)
    local st = botKey and botStates[NormalizeKey(botKey)] or ActiveState()
    if not st then
        return COLORS.MUTED .. "Select a companion to inspect equipped gear." .. COLORS.RESET
    end

    local g = st.gear
    local out = {}
    table.insert(out, COLORS.HEADER .. "Companion Gear (Click slot to Unequip): " .. tostring(st.name or st.guid or "Companion") .. COLORS.RESET)
    table.insert(out, string.format(
        "%sEquipped:%s %d/19  |  %sDurability:%s %d%%  |  %sBroken:%s %d",
        COLORS.LABEL, COLORS.RESET, tonumber(g.equipped) or 0,
        COLORS.LABEL, COLORS.RESET, tonumber(g.durability) or 100,
        COLORS.LABEL, COLORS.RESET, tonumber(g.broken) or 0))
    local slotCount = table.getn(g.slots)
    if slotCount == 0 then
        table.insert(out, COLORS.MUTED .. "No gear data received yet. Click Refresh or run .azerothfriend gear <name>." .. COLORS.RESET)
    elseif not summaryOnly then
        for i = 1, slotCount do
            local s = g.slots[i]
            local label = tostring(s.label or ("Slot " .. tostring(s.slot or i)))
            if not s.entry or s.entry == 0 then
                table.insert(out, COLORS.LABEL .. "  " .. label .. ": " .. COLORS.MUTED .. "(empty)" .. COLORS.RESET)
            else
                local bTag = IsBoPBind(s.bind) and (COLORS.ORANGE .. " [BoP]" .. COLORS.RESET) or ""
                local dur = ""
                if s.maxdur and s.maxdur > 0 then
                    local dCol = (s.dur == 0) and COLORS.ALERT or COLORS.MUTED
                    dur = dCol .. string.format(" (%d/%d)", s.dur or 0, s.maxdur) .. COLORS.RESET
                end
                table.insert(out, COLORS.LABEL .. "  " .. label .. ": " .. COLORS.RESET .. QualityColoredName(s.name, s.quality) .. bTag .. dur)
            end
        end
    end
    return table.concat(out, "\n")
end

function AFFormatBagsText(botKey, summaryOnly)
    local st = botKey and botStates[NormalizeKey(botKey)] or ActiveState()
    if not st then
        return COLORS.MUTED .. "Select a companion to inspect bags." .. COLORS.RESET
    end

    local b = st.bags
    local out = {}
    table.insert(out, COLORS.HEADER .. "Companion Bags (Click item for actions): " .. tostring(st.name or st.guid or "Companion") .. COLORS.RESET)
    table.insert(out, string.format(
        "%sPage:%s %d / %d  |  %sFree Slots:%s %d / %d  |  %sPage Size:%s %d",
        COLORS.LABEL, COLORS.RESET, tonumber(b.page) or 1, tonumber(b.pages) or 1,
        COLORS.LABEL, COLORS.RESET, tonumber(b.freeSlots) or 0, tonumber(b.totalSlots) or 0,
        COLORS.LABEL, COLORS.RESET, tonumber(b.pageSize) or DEFAULT_BAG_PAGE_SIZE))

    local cCount = table.getn(b.containers)
    if cCount > 0 then
        local parts = {}
        for i = 1, cCount do
            local c = b.containers[i]
            if c.equipped then
                table.insert(parts, string.format("[%d] %s (%d/%d)", c.index, tostring(c.name or "Bag"), c.free or 0, c.total or 0))
            else
                table.insert(parts, string.format("[%d] (empty)", c.index))
            end
        end
        table.insert(out, COLORS.MUTED .. "  Containers: " .. table.concat(parts, " | ") .. COLORS.RESET)
    end
    local itemCount = table.getn(b.items)
    if itemCount == 0 then
        table.insert(out, COLORS.MUTED .. "No bag page received yet. Click Refresh or run .azerothfriend bags <name>." .. COLORS.RESET)
    elseif not summaryOnly then
        for i = 1, itemCount do
            local item = b.items[i]
            local slotTag = string.format("  B%d:%02d ", tonumber(item.bag) or 0, tonumber(item.slot) or i)
            if not item.entry or item.entry == 0 then
                table.insert(out, COLORS.LABEL .. slotTag .. COLORS.MUTED .. "(empty)" .. COLORS.RESET)
            else
                local qty = (item.count and item.count > 1) and (COLORS.VALUE .. " x" .. tostring(item.count) .. COLORS.RESET) or ""
                table.insert(out, COLORS.LABEL .. slotTag .. COLORS.RESET .. QualityColoredName(item.name, item.quality) .. qty)
            end
        end
    end
    return table.concat(out, "\n")
end

function AFFormatCraftText(botKey)
    local st = botKey and botStates[NormalizeKey(botKey)] or ActiveState()
    if not st then
        return COLORS.MUTED .. "Select a companion to inspect crafting & recipes." .. COLORS.RESET
    end

    local c = st.craft
    local out = {}
    table.insert(out, COLORS.HEADER .. "Companion Crafting: " .. tostring(st.name or st.guid or "Companion") .. COLORS.RESET)
    local pCount = table.getn(c.professions)
    if pCount > 0 then
        local parts = {}
        for i = 1, pCount do
            local p = c.professions[i]
            table.insert(parts, string.format("%s (%d/%d)", tostring(p.name or "Prof"), tonumber(p.skill) or 0, tonumber(p.max) or 300))
        end
        table.insert(out, COLORS.LABEL .. "Professions: " .. COLORS.VALUE .. table.concat(parts, "  |  ") .. COLORS.RESET)
    else
        table.insert(out, COLORS.MUTED .. "Professions: none reported yet." .. COLORS.RESET)
    end
    if table.getn(c.recipes) == 0 then
        table.insert(out, COLORS.MUTED .. "No crafting recipes received yet. Click Refresh or run .af craftlist <name>." .. COLORS.RESET)
    end
    return table.concat(out, "\n")
end

local function OpenRowContextMenu(rowData)
    if not rowData then return end
    local st = ActiveState()
    local botName = st and (st.name or st.guid)
    if not botName or botName == "" then return end

    if not inspectorDropDown then
        inspectorDropDown = CreateFrame("Frame", "AzerothFriendInspectorDropDown", UIParent, "UIDropDownMenuTemplate")
    end

    UIDropDownMenu_Initialize(inspectorDropDown, function(level)
        local lvl = level or 1
        if activeMode == "gear" then
            local slotData = rowData.slotData
            if not slotData or not slotData.entry or slotData.entry == 0 then return end
            local titleInfo = { text = tostring(slotData.name or "Equipped Item"), isTitle = 1, notCheckable = 1 }
            UIDropDownMenu_AddButton(titleInfo, lvl)

            local info = {
                text = "Unequip",
                notCheckable = 1,
                func = function()
                    SendBotRunCommand(botName, "unequip", tostring(slotData.slot or slotData.entry))
                end,
            }
            UIDropDownMenu_AddButton(info, lvl)
        elseif activeMode == "bags" then
            local item = rowData.itemData
            if not item or not item.entry or item.entry == 0 then return end

            local titleInfo = { text = tostring(item.name or "Bag Item"), isTitle = 1, notCheckable = 1 }
            UIDropDownMenu_AddButton(titleInfo, lvl)

            local itemRef = tostring(item.entry)
            UIDropDownMenu_AddButton({
                text = "Give to me (Trade)",
                notCheckable = 1,
                func = function()
                    SendBotRunCommand(botName, "trade_set_item", itemRef)
                end,
            }, lvl)

            if item.equipable then
                UIDropDownMenu_AddButton({
                    text = "Equip",
                    notCheckable = 1,
                    func = function()
                        SendBotRunCommand(botName, "equip", itemRef)
                    end,
                }, lvl)
            end

            if item.usable then
                UIDropDownMenu_AddButton({
                    text = "Use",
                    notCheckable = 1,
                    func = function()
                        SendBotRunCommand(botName, "use_item", itemRef)
                    end,
                }, lvl)
            end

            if item.disenchant then
                UIDropDownMenu_AddButton({
                    text = "Disenchant",
                    notCheckable = 1,
                    func = function()
                        SendBotRunCommand(botName, "disenchant", itemRef)
                    end,
                }, lvl)
            end

            UIDropDownMenu_AddButton({
                text = "Sell to Vendor",
                notCheckable = 1,
                func = function()
                    SendBotRunCommand(botName, "sell", itemRef)
                end,
            }, lvl)

            UIDropDownMenu_AddButton({
                text = "Deposit to Bank",
                notCheckable = 1,
                func = function()
                    SendBotRunCommand(botName, "bank", "deposit," .. itemRef)
                end,
            }, lvl)

            UIDropDownMenu_AddButton({
                text = "Send by Mail",
                notCheckable = 1,
                func = function()
                    SendBotRunCommand(botName, "send_mail", itemRef)
                end,
            }, lvl)

            UIDropDownMenu_AddButton({
                text = "Sell on Auction",
                notCheckable = 1,
                func = function()
                    local defPrice = (item.sell and item.sell > 0) and tostring(item.sell * 2) or ""
                    StaticPopup_Show("AZEROTHFRIEND_AH_SELL", tostring(item.name or itemRef), nil, {
                        botName = botName,
                        itemEntry = item.entry,
                        defaultPrice = defPrice,
                    })
                end,
            }, lvl)

            UIDropDownMenu_AddButton({
                text = "|cFFFF4444Destroy|r",
                notCheckable = 1,
                func = function()
                    StaticPopup_Show("AZEROTHFRIEND_CONFIRM_DESTROY", tostring(item.name or itemRef), nil, {
                        botName = botName,
                        itemEntry = item.entry,
                    })
                end,
            }, lvl)
        end
    end, "MENU")

    ToggleDropDownMenu(1, nil, inspectorDropDown, "cursor", 0, 0)
end

local function ShowRowTooltip(btn)
    if not btn or not btn.rowData or not GameTooltip then return end
    local d = btn.rowData
    GameTooltip:SetOwner(btn, "ANCHOR_RIGHT")
    GameTooltip:ClearLines()

    if activeMode == "gear" and d.slotData then
        local s = d.slotData
        GameTooltip:AddLine(tostring(s.label or "Slot"), 0.7, 0.85, 1.0)
        if not s.entry or s.entry == 0 then
            GameTooltip:AddLine("(empty)", 0.55, 0.55, 0.55)
        else
            GameTooltip:AddLine(QualityColoredName(s.name, s.quality))
            GameTooltip:AddLine(string.format("Item ID: %d  |  iLvl: %d", tonumber(s.entry) or 0, tonumber(s.ilvl) or 0), 0.8, 0.8, 0.8)
            local bTag = FormatBindTag(s.bind)
            if bTag ~= "" then
                GameTooltip:AddLine("Binding: " .. bTag, 0.9, 0.75, 0.4)
            end
            if s.maxdur and s.maxdur > 0 then
                GameTooltip:AddLine(string.format("Durability: %d / %d", tonumber(s.dur) or 0, tonumber(s.maxdur) or 0), 0.8, 0.8, 0.8)
            end
            GameTooltip:AddLine("Click for Unequip menu", 0.3, 1.0, 0.5)
        end
    elseif activeMode == "bags" and d.itemData then
        local item = d.itemData
        local slotLabel = string.format("Bag %d, Slot %d", tonumber(item.bag) or 0, tonumber(item.slot) or 0)
        if not item.entry or item.entry == 0 then
            GameTooltip:AddLine(slotLabel, 0.7, 0.85, 1.0)
            GameTooltip:AddLine("(empty)", 0.55, 0.55, 0.55)
        else
            GameTooltip:AddLine(QualityColoredName(item.name, item.quality))
            local meta = string.format("%s  |  ID: %d  |  iLvl: %d", slotLabel, tonumber(item.entry) or 0, tonumber(item.ilvl) or 0)
            GameTooltip:AddLine(meta, 0.8, 0.8, 0.8)
            if item.class and item.class ~= "" then
                local cls = tostring(item.class)
                if item.subclass and item.subclass ~= "" then
                    cls = cls .. " / " .. tostring(item.subclass)
                end
                GameTooltip:AddLine("Type: " .. cls, 0.75, 0.85, 0.95)
            end
            local bTag = FormatBindTag(item.bind)
            if bTag ~= "" then
                GameTooltip:AddLine("Binding: " .. bTag, 0.9, 0.75, 0.4)
            end
            local flags = {}
            if item.equipable then table.insert(flags, "Equipable") end
            if item.usable then table.insert(flags, "Usable") end
            if item.disenchant then table.insert(flags, "Disenchantable") end
            if table.getn(flags) > 0 then
                GameTooltip:AddLine(table.concat(flags, "  |  "), 0.5, 0.9, 1.0)
            end
            if item.sell and item.sell > 0 then
                GameTooltip:AddLine("Vendor Sell: " .. FormatCopper(item.sell), 1.0, 0.85, 0.3)
            end
            GameTooltip:AddLine("Click for item actions menu", 0.3, 1.0, 0.5)
        end
    elseif activeMode == "craft" and d.recipeData then
        local r = d.recipeData
        GameTooltip:AddLine(tostring(r.name or "Recipe"), 1.0, 0.82, 0.2)
        if r.skill and r.skill ~= "" then
            GameTooltip:AddLine("Skill: " .. tostring(r.skill), 0.75, 0.85, 0.95)
        end
        if r.spell and r.spell > 0 then
            GameTooltip:AddLine("Spell ID: " .. tostring(r.spell), 0.7, 0.7, 0.7)
        end
        GameTooltip:AddLine("Craftable: " .. tostring(r.craftable or 0), 0.5, 1.0, 0.6)
        if r.reagents and r.reagents ~= "" then
            GameTooltip:AddLine("Reagents: " .. tostring(r.reagents), 0.85, 0.85, 0.85, 1)
        end
        GameTooltip:AddLine("Click row or 1 / 5 / All to craft", 0.3, 1.0, 0.5)
    end
    GameTooltip:Show()
end

local function RefreshInspectorUI()
    if not inspectorFrame then return end
    local st = ActiveState()
    if statusText then
        local who = st and tostring(st.name or st.guid or "Companion") or "No companion selected"
        local modeTag = (activeMode == "diag") and "Diagnostics" or "Interactive"
        statusText:SetText(who .. "  |  Mode: " .. string.upper(activeMode) .. " (" .. modeTag .. ")")
    end
    for mode, btn in pairs(modeButtons) do
        if mode == activeMode then
            btn:LockHighlight()
        else
            btn:UnlockHighlight()
        end
    end

    local text
    if activeMode == "gear" then
        text = AFFormatGearText(nil, true)
    elseif activeMode == "bags" then
        text = AFFormatBagsText(nil, true)
    elseif activeMode == "craft" then
        text = AFFormatCraftText()
    else
        text = AFFormatPlannerDiagnosticsText()
    end

    if bodyText then
        bodyText:SetText(text)
        local w = bodyText.GetWidth and bodyText:GetWidth() or 480
        local h = AF_EstimateTextHeight and AF_EstimateTextHeight(text, w, 40) or 60
        bodyText:SetHeight(h)
    end

    local startY = -8
    if bodyText then
        startY = -(bodyText:GetHeight() + 12)
    end

    if craftBar then
        if activeMode == "craft" then
            craftBar:ClearAllPoints()
            craftBar:SetPoint("TOPLEFT", scrollChild, "TOPLEFT", 2, startY)
            craftBar:Show()
            local c = st and st.craft or nil
            if c and c.active then
                craftStatusText:SetText(string.format("%sActive Craft:%s %s (%d/%d)",
                    COLORS.SUCCESS, COLORS.RESET,
                    tostring(c.recipeName ~= "" and c.recipeName or ("Spell #" .. tostring(c.spellId or 0))),
                    tonumber(c.done) or 0, tonumber(c.total) or 0))
                cancelCraftBtn:Enable()
            else
                craftStatusText:SetText(COLORS.MUTED .. "Active Craft: Idle" .. COLORS.RESET)
                cancelCraftBtn:Disable()
            end
            startY = startY - 28
        else
            craftBar:Hide()
        end
    end

    local rowCount = 0
    if activeMode == "gear" and st and st.gear then
        local slots = st.gear.slots or {}
        local count = math.min(MAX_ROW_POOL, table.getn(slots))
        for i = 1, count do
            local s = slots[i]
            local row = rowPool[i]
            row:ClearAllPoints()
            row:SetPoint("TOPLEFT", scrollChild, "TOPLEFT", 2, startY - (i - 1) * 21)
            local label = tostring(s.label or ("Slot " .. tostring(s.slot or i)))
            if not s.entry or s.entry == 0 then
                row.leftText:SetText(COLORS.LABEL .. label .. ": " .. COLORS.MUTED .. "(empty)" .. COLORS.RESET)
                row.rightText:SetText("")
            else
                local bTag = IsBoPBind(s.bind) and (COLORS.ORANGE .. " [BoP]" .. COLORS.RESET) or ""
                row.leftText:SetText(COLORS.LABEL .. label .. ": " .. COLORS.RESET .. QualityColoredName(s.name, s.quality) .. bTag)
                local dur = ""
                if s.maxdur and s.maxdur > 0 then
                    local dCol = (s.dur == 0) and COLORS.ALERT or COLORS.MUTED
                    dur = dCol .. string.format("%d/%d ", s.dur or 0, s.maxdur) .. COLORS.RESET
                end
                row.rightText:SetText(dur .. COLORS.MUTED .. "ilvl " .. tostring(tonumber(s.ilvl) or 0) .. COLORS.RESET)
            end
            row.rowData = { slotData = s }
            row.craft1Btn:Hide()
            row.craft5Btn:Hide()
            row.craftAllBtn:Hide()
            row:Show()
            rowCount = i
        end
    elseif activeMode == "bags" and st and st.bags then
        local items = st.bags.items or {}
        local count = math.min(MAX_ROW_POOL, table.getn(items))
        for i = 1, count do
            local item = items[i]
            local row = rowPool[i]
            row:ClearAllPoints()
            row:SetPoint("TOPLEFT", scrollChild, "TOPLEFT", 2, startY - (i - 1) * 21)
            local slotTag = string.format("B%d:%02d ", tonumber(item.bag) or 0, tonumber(item.slot) or i)
            if not item.entry or item.entry == 0 then
                row.leftText:SetText(COLORS.LABEL .. slotTag .. COLORS.MUTED .. "(empty)" .. COLORS.RESET)
                row.rightText:SetText("")
            else
                local qty = (item.count and item.count > 1) and (COLORS.VALUE .. " x" .. tostring(item.count) .. COLORS.RESET) or ""
                local tags = ""
                if IsBoPBind(item.bind) then
                    tags = tags .. COLORS.ORANGE .. " [BoP]" .. COLORS.RESET
                end
                if item.disenchant then
                    tags = tags .. COLORS.CYAN .. " [DE]" .. COLORS.RESET
                end
                row.leftText:SetText(COLORS.LABEL .. slotTag .. COLORS.RESET .. QualityColoredName(item.name, item.quality) .. qty .. tags)
                local rightParts = {}
                if item.ilvl and item.ilvl > 0 then
                    table.insert(rightParts, "i" .. tostring(item.ilvl))
                end
                if item.sell and item.sell > 0 then
                    table.insert(rightParts, FormatCopper(item.sell))
                end
                row.rightText:SetText(COLORS.MUTED .. table.concat(rightParts, " ") .. COLORS.RESET)
            end
            row.rowData = { itemData = item }
            row.craft1Btn:Hide()
            row.craft5Btn:Hide()
            row.craftAllBtn:Hide()
            row:Show()
            rowCount = i
        end
    elseif activeMode == "craft" and st and st.craft then
        local recipes = st.craft.recipes or {}
        local totalRecipes = table.getn(recipes)
        local page = ClampPage(st.craft.page or 1, st.craft.pages or 1)
        local startIdx = (page - 1) * MAX_ROW_POOL + 1
        local endIdx = math.min(totalRecipes, startIdx + MAX_ROW_POOL - 1)
        local rowIdx = 0
        for idx = startIdx, endIdx do
            rowIdx = rowIdx + 1
            local r = recipes[idx]
            local row = rowPool[rowIdx]
            row:ClearAllPoints()
            row:SetPoint("TOPLEFT", scrollChild, "TOPLEFT", 2, startY - (rowIdx - 1) * 21)
            local canCount = tonumber(r.craftable) or 0
            local cCol = (canCount > 0) and COLORS.SUCCESS or COLORS.MUTED
            local skillTag = (r.skill and r.skill ~= "") and (COLORS.LABEL .. "[" .. tostring(r.skill) .. "] " .. COLORS.RESET) or ""
            row.leftText:SetText(skillTag .. COLORS.VALUE .. tostring(r.name or "Recipe") .. COLORS.RESET .. " " .. cCol .. "(" .. tostring(canCount) .. ")" .. COLORS.RESET)
            row.rightText:SetText("")
            row.rowData = { recipeData = r }
            row.craft1Btn:Show()
            row.craft5Btn:Show()
            row.craftAllBtn:Show()
            row:Show()
        end
        rowCount = rowIdx
    end

    for i = rowCount + 1, MAX_ROW_POOL do
        if rowPool[i] then
            rowPool[i].rowData = nil
            rowPool[i]:Hide()
        end
    end

    if scrollChild then
        local totalH = math.abs(startY) + rowCount * 21 + 16
        if totalH < 260 then totalH = 260 end
        scrollChild:SetHeight(totalH)
        AF_SyncScrollFrame(scrollFrame, false)
    end

    if pageLabelText then
        if activeMode == "bags" and st and st.bags then
            pageLabelText:SetText("Page " .. tostring(st.bags.page or 1) .. "/" .. tostring(st.bags.pages or 1))
        elseif activeMode == "craft" and st and st.craft then
            pageLabelText:SetText("Page " .. tostring(st.craft.page or 1) .. "/" .. tostring(st.craft.pages or 1))
        else
            pageLabelText:SetText("")
        end
    end
    if prevPageBtn and nextPageBtn then
        local curPage, totalPages = 1, 1
        if activeMode == "bags" and st and st.bags then
            curPage = st.bags.page or 1
            totalPages = st.bags.pages or 1
        elseif activeMode == "craft" and st and st.craft then
            curPage = st.craft.page or 1
            totalPages = st.craft.pages or 1
        end
        if (activeMode == "bags" or activeMode == "craft") and totalPages > 1 then
            if curPage > 1 then prevPageBtn:Enable() else prevPageBtn:Disable() end
            if curPage < totalPages then nextPageBtn:Enable() else nextPageBtn:Disable() end
        else
            prevPageBtn:Disable()
            nextPageBtn:Disable()
        end
    end
end

local function ParsePlannerDiag(st, bodyOrLines)
    local lines = (type(bodyOrLines) == "table") and bodyOrLines or SplitLines(bodyOrLines)
    local parsedEvents = {}
    local sawHeader = false
    for i = 1, table.getn(lines) do
        local f = ParsePipeFields(lines[i])
        if f._tag == "HEADER" then
            sawHeader = true
            st.native.running = (f.running == "1" or f.running == "true")
            st.native.eligible = tonumber(f.eligible) or 0
            st.native.scheduled = tonumber(f.scheduled) or 0
            st.native.valid = tonumber(f.valid) or 0
            st.native.failed = tonumber(f.failed) or 0
            st.counts.requested = tonumber(f.requested) or 0
            st.counts.rejected = tonumber(f.rejected) or 0
            st.counts.dispatched = tonumber(f.dispatched) or 0
            st.counts.completed = tonumber(f.completed) or 0
            st.counts.exec_failed = tonumber(f.exec_failed) or 0
            st.counts.interrupted = tonumber(f.interrupted) or 0
        elseif f._tag == "EVENT" then
            local stage = ClassifyStage(f.stage, f.kind, f.code, f.reason)
            table.insert(parsedEvents, {
                seq = tonumber(f.seq) or 0,
                ts = tonumber(f.ts) or 0,
                stage = stage,
                kind = f.kind or "",
                action = f.action or "",
                plan = f.plan or "",
                step = tonumber(f.step) or 0,
                total = tonumber(f.total) or 1,
                rev = tonumber(f.rev) or 0,
                code = f.code or "",
                reason = f.reason or "",
            })
        end
    end
    if sawHeader then
        st.events = parsedEvents
        while table.getn(st.events) > MAX_EVENT_HISTORY do
            table.remove(st.events, 1)
        end
    end
end

local function ParseGear(st, bodyOrLines)
    local lines = (type(bodyOrLines) == "table") and bodyOrLines or SplitLines(bodyOrLines)
    local slots = {}
    local sawHeader = false
    for i = 1, table.getn(lines) do
        local f = ParsePipeFields(lines[i])
        if f._tag == "HEADER" then
            sawHeader = true
            st.gear.equipped = tonumber(f.equipped) or 0
            st.gear.broken = tonumber(f.broken) or 0
            st.gear.durability = tonumber(f.durability) or 100
        elseif f._tag == "SLOT" then
            table.insert(slots, {
                slot = tonumber(f.slot) or 0,
                label = f.label or "Slot",
                entry = tonumber(f.entry) or 0,
                name = f.name or "",
                quality = tonumber(f.quality) or 1,
                ilvl = tonumber(f.ilvl) or 0,
                dur = tonumber(f.dur) or 0,
                maxdur = tonumber(f.maxdur) or 0,
                bind = f.bind or "",
            })
        end
    end
    if sawHeader then
        st.gear.slots = slots
        st.gear.updatedAt = GetTime and GetTime() or 0
    end
end

local function ParseBags(st, bodyOrLines)
    local lines = (type(bodyOrLines) == "table") and bodyOrLines or SplitLines(bodyOrLines)
    local containers = {}
    local items = {}
    local sawHeader = false
    for i = 1, table.getn(lines) do
        local f = ParsePipeFields(lines[i])
        if f._tag == "HEADER" then
            sawHeader = true
            st.bags.pages = math.max(1, tonumber(f.pages) or 1)
            st.bags.page = ClampPage(f.page, st.bags.pages)
            st.bags.pageSize = ClampPageSize(f.page_size)
            st.bags.totalSlots = tonumber(f.total_slots) or 0
            st.bags.freeSlots = tonumber(f.free_slots) or 0
        elseif f._tag == "BAG" then
            table.insert(containers, {
                index = tonumber(f.index) or 0,
                name = f.name or "Bag",
                equipped = (f.equipped == "1" or f.equipped == "true"),
                total = tonumber(f.total) or 0,
                free = tonumber(f.free) or 0,
            })
        elseif f._tag == "ITEM" then
            table.insert(items, {
                bag = tonumber(f.bag) or 0,
                slot = tonumber(f.slot) or 0,
                entry = tonumber(f.entry) or 0,
                name = f.name or "",
                quality = tonumber(f.quality) or 1,
                count = tonumber(f.count) or 0,
                ilvl = tonumber(f.ilvl) or 0,
                class = f.class or "",
                subclass = f.subclass or "",
                invtype = tonumber(f.invtype) or f.invtype or 0,
                bind = f.bind or "",
                disenchant = (f.disenchant == "1" or f.disenchant == "true"),
                usable = (f.usable == "1" or f.usable == "true"),
                equipable = (f.equipable == "1" or f.equipable == "true"),
                sell = tonumber(f.sell) or 0,
            })
        end
    end
    if sawHeader then
        st.bags.containers = containers
        st.bags.items = items
        st.bags.updatedAt = GetTime and GetTime() or 0
    end
end

local function ParseCraft(st, bodyOrLines)
    local lines = (type(bodyOrLines) == "table") and bodyOrLines or SplitLines(bodyOrLines)
    local profs = {}
    local recipes = {}
    local sawHeader = false
    local activeFlag = false
    local activeSpell = 0
    local activeRecipe = ""
    local activeDone = 0
    local activeTotal = 0

    for i = 1, table.getn(lines) do
        local f = ParsePipeFields(lines[i])
        if f._tag == "HEADER" then
            sawHeader = true
            activeFlag = (f.active == "1" or f.active == "true")
            activeSpell = tonumber(f.spell or f.spellid) or 0
            activeRecipe = f.recipe or f.active_recipe or f.name or ""
            activeDone = tonumber(f.done) or 0
            activeTotal = tonumber(f.total) or 0
        elseif f._tag == "ACTIVE" then
            activeFlag = (f.active == nil) and true or (f.active == "1" or f.active == "true")
            activeSpell = tonumber(f.spell or f.spellid) or activeSpell
            activeRecipe = f.name or f.recipe or activeRecipe
            activeDone = tonumber(f.done) or activeDone
            activeTotal = tonumber(f.total) or activeTotal
        elseif f._tag == "PROF" or f._tag == "PROFESSION" then
            table.insert(profs, {
                id = tonumber(f.id) or 0,
                name = f.name or "Profession",
                skill = tonumber(f.skill or f.value) or 0,
                max = tonumber(f.max) or 300,
            })
        elseif f._tag == "RECIPE" then
            table.insert(recipes, {
                spell = tonumber(f.spell or f.spellid or f.id) or 0,
                name = f.name or "Recipe",
                skill = f.skill or f.prof or "",
                color = f.color or f.difficulty or "",
                craftable = tonumber(f.craftable or f.can_craft or f.count) or 0,
                reagents = f.reagents or f.mats or "",
            })
        end
    end
    if sawHeader then
        st.craft.active = activeFlag
        st.craft.spellId = activeSpell
        st.craft.recipeName = activeRecipe
        st.craft.done = activeDone
        st.craft.total = activeTotal
        st.craft.professions = profs
        st.craft.recipes = recipes
        local nRec = table.getn(recipes)
        st.craft.pages = math.max(1, math.floor((nRec + MAX_ROW_POOL - 1) / MAX_ROW_POOL))
        st.craft.page = ClampPage(st.craft.page or 1, st.craft.pages)
        st.craft.updatedAt = GetTime and GetTime() or 0
    end
end

function AFProcessInspectorMessage(message)
    if type(message) ~= "string" then return false end

    local envGuid, envName, envBody = AF_Match(message, "^%[AFBOT (%d+) ([^%]]+)%] (.*)$")
    local raw = envBody or message
    local tag, body = AF_Match(raw, "^%[(FRIEND_[%u_]+)%]%s*(.*)$")
    if not tag then
        return false
    end

    if tag == "FRIEND_PLANNER_DIAG" then
        local lines = SplitLines(body)
        local hdr = ParsePipeFields(lines[1] or "")
        local st = FindOrCreateState(envGuid or hdr.guid, envName or hdr.bot)
        if not currentKey then
            currentKey = NormalizeKey(st.guid or st.name)
        end
        ParsePlannerDiag(st, lines)
        RefreshInspectorUI()
        return true
    elseif tag == "FRIEND_GEAR" then
        local lines = SplitLines(body)
        local hdr = ParsePipeFields(lines[1] or "")
        local st = FindOrCreateState(envGuid or hdr.guid, envName or hdr.bot)
        if not currentKey then
            currentKey = NormalizeKey(st.guid or st.name)
        end
        ParseGear(st, lines)
        RefreshInspectorUI()
        return true
    elseif tag == "FRIEND_BAGS" then
        local lines = SplitLines(body)
        local hdr = ParsePipeFields(lines[1] or "")
        local st = FindOrCreateState(envGuid or hdr.guid, envName or hdr.bot)
        if not currentKey then
            currentKey = NormalizeKey(st.guid or st.name)
        end
        ParseBags(st, lines)
        RefreshInspectorUI()
        return true
    elseif tag == "FRIEND_CRAFT" then
        local lines = SplitLines(body)
        local hdr = ParsePipeFields(lines[1] or "")
        local st = FindOrCreateState(envGuid or hdr.guid, envName or hdr.bot)
        if not currentKey then
            currentKey = NormalizeKey(st.guid or st.name)
        end
        ParseCraft(st, lines)
        RefreshInspectorUI()
        return true
    elseif tag == "FRIEND_DIAG" then
        local f = ParsePipeFields(body)
        local st = FindOrCreateState(envGuid or f.guid, envName or f.bot)
        if f.nativerunning ~= nil then
            st.native.running = (f.nativerunning == "1" or f.nativerunning == "true")
            st.native.eligible = tonumber(f.nativeeligible) or st.native.eligible
            st.native.scheduled = tonumber(f.nativescheduled) or st.native.scheduled
            st.native.valid = tonumber(f.nativevalid) or st.native.valid
            st.native.failed = tonumber(f.nativefailed) or st.native.failed
            RefreshInspectorUI()
        end
        return false -- Let AzerothFriendUI.lua also consume FRIEND_DIAG
    end

    return false
end

-- Chain onto AFProcessExtension automatically if already defined (e.g. by AzerothFriendGoals.lua).
local prevProcessExtension = AFProcessExtension
function AFProcessExtension(message)
    if AFProcessInspectorMessage(message) then
        return true
    end
    if prevProcessExtension then
        return prevProcessExtension(message)
    end
    return false
end

function AFSelectInspectorBot(guid, name)
    currentKey = nil
    if guid or name then
        local st = FindOrCreateState(guid, name)
        currentKey = NormalizeKey(st.guid or st.name)
    end
    RefreshInspectorUI()
end

function AFGetInspectorState(botKey)
    if botKey then
        return botStates[NormalizeKey(botKey)]
    end
    return ActiveState()
end

function AFOnMonitorInspectorPage(guid, page, lines)
    if not guid then return end
    local expanded = {}
    if type(lines) == "table" then
        for i = 1, table.getn(lines) do
            local entry = lines[i]
            if type(entry) == "string" and string.find(entry, "\n", 1, true) then
                local sub = SplitLines(entry)
                for j = 1, table.getn(sub) do
                    table.insert(expanded, sub[j])
                end
            else
                table.insert(expanded, entry)
            end
        end
    end
    local st = FindOrCreateState(guid, nil)
    if not currentKey then
        currentKey = NormalizeKey(st.guid or st.name)
    end
    RefreshInspectorUI()
end

function AFRequestCompanionDiag(guidOrName)
    local st = ActiveState()
    local target = guidOrName or (st and (st.guid or st.name))
    if not target then return false end
    if tonumber(target) then
        SendAddonPayload("DIAG\t" .. tostring(tonumber(target)))
        return true
    elseif SendChatMessage then
        SendChatMessage(".azerothfriend results " .. tostring(target), "SAY")
        return true
    end
    return false
end

function AFRequestCompanionGear(guidOrName)
    local st = ActiveState()
    local target = guidOrName or (st and (st.guid or st.name))
    if not target then return false end
    if tonumber(target) then
        SendAddonPayload("GEAR\t" .. tostring(tonumber(target)))
        return true
    elseif SendChatMessage then
        SendChatMessage(".azerothfriend gear " .. tostring(target), "SAY")
        return true
    end
    return false
end

function AFRequestCompanionBags(guidOrName, page, pageSize)
    local st = ActiveState()
    local target = guidOrName or (st and (st.guid or st.name))
    if not target then return false end
    local pSize = ClampPageSize(pageSize or (st and st.bags and st.bags.pageSize) or DEFAULT_BAG_PAGE_SIZE)
    local totalPages = (st and st.bags and st.bags.pages) or 1
    local reqPage = ClampPage(page or (st and st.bags and st.bags.page) or 1, math.max(totalPages, tonumber(page) or 1))
    if tonumber(target) then
        SendAddonPayload("BAGS\t" .. tostring(tonumber(target)) .. "\t" .. tostring(reqPage) .. "\t" .. tostring(pSize))
        return true
    elseif SendChatMessage then
        SendChatMessage(".azerothfriend bags " .. tostring(target) .. " " .. tostring(reqPage), "SAY")
        return true
    end
    return false
end

function AFRequestCompanionCraft(guidOrName)
    local st = ActiveState()
    local target = guidOrName or (st and (st.guid or st.name))
    if not target then return false end
    if tonumber(target) then
        SendAddonPayload("CRAFT\t" .. tostring(tonumber(target)))
        return true
    elseif SendChatMessage then
        SendChatMessage(".af craftlist " .. tostring(target), "SAY")
        return true
    end
    return false
end

function AFNextBagPage()
    local st = ActiveState()
    if not st then return false end
    if activeMode == "craft" and st.craft then
        local cur = st.craft.page or 1
        local total = st.craft.pages or 1
        local nextP = ClampPage(cur + 1, total)
        if nextP == cur then return false end
        st.craft.page = nextP
        RefreshInspectorUI()
        return true
    end
    local cur = (st.bags and st.bags.page) or 1
    local total = (st.bags and st.bags.pages) or 1
    local nextP = ClampPage(cur + 1, total)
    if nextP == cur then return false end
    return AFRequestCompanionBags(st.guid or st.name, nextP, st.bags.pageSize)
end

function AFPrevBagPage()
    local st = ActiveState()
    if not st then return false end
    if activeMode == "craft" and st.craft then
        local cur = st.craft.page or 1
        local total = st.craft.pages or 1
        local prevP = ClampPage(cur - 1, total)
        if prevP == cur then return false end
        st.craft.page = prevP
        RefreshInspectorUI()
        return true
    end
    local cur = (st.bags and st.bags.page) or 1
    local total = (st.bags and st.bags.pages) or 1
    local prevP = ClampPage(cur - 1, total)
    if prevP == cur then return false end
    return AFRequestCompanionBags(st.guid or st.name, prevP, st.bags.pageSize)
end

local function CreateRowPool()
    if table.getn(rowPool) > 0 or not scrollChild then return end

    craftBar = CreateFrame("Frame", "AzerothFriendInspectorCraftBar", scrollChild)
    AF_SetSize(craftBar, 490, 24)
    if craftBar.SetBackdrop then
        craftBar:SetBackdrop({
            bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
            edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
            tile = true, tileSize = 8, edgeSize = 8,
            insets = { left = 2, right = 2, top = 2, bottom = 2 },
        })
        craftBar:SetBackdropColor(0.08, 0.10, 0.14, 0.72)
        craftBar:SetBackdropBorderColor(0.38, 0.44, 0.55, 0.85)
    end
    craftStatusText = craftBar:CreateFontString("AzerothFriendInspectorCraftStatus", "OVERLAY", "GameFontHighlightSmall")
    craftStatusText:SetPoint("LEFT", craftBar, "LEFT", 6, 0)
    craftStatusText:SetPoint("RIGHT", craftBar, "RIGHT", -104, 0)
    craftStatusText:SetJustifyH("LEFT")
    craftStatusText:SetText("Active Craft: Idle")

    cancelCraftBtn = CreateFrame("Button", "AzerothFriendInspectorCancelCraftBtn", craftBar, "UIPanelButtonTemplate")
    AF_SetSize(cancelCraftBtn, 94, 18)
    cancelCraftBtn:SetPoint("RIGHT", craftBar, "RIGHT", -4, 0)
    cancelCraftBtn:SetText("Cancel Craft")
    cancelCraftBtn:SetScript("OnClick", function()
        local st = ActiveState()
        local botName = st and (st.name or st.guid)
        if botName and SendChatMessage then
            SendChatMessage(".azerothfriend cancel " .. tostring(botName) .. " craft", "SAY")
        end
    end)
    craftBar:Hide()

    local function TriggerCraftQty(btn, qty)
        local parent = btn:GetParent()
        local d = parent and parent.rowData
        local r = d and d.recipeData
        local st = ActiveState()
        local botName = st and (st.name or st.guid)
        if not r or not botName then return end
        local ref = (r.spell and r.spell > 0) and tostring(r.spell) or tostring(r.name or "")
        if ref ~= "" then
            SendBotRunCommand(botName, "craft", ref .. "," .. tostring(qty))
        end
    end

    for i = 1, MAX_ROW_POOL do
        local row = CreateFrame("Button", "AzerothFriendInspectorRow" .. i, scrollChild)
        AF_SetSize(row, 490, 20)
        row:RegisterForClicks("LeftButtonUp", "RightButtonUp")

        local hl = row:CreateTexture(nil, "HIGHLIGHT")
        hl:SetAllPoints(row)
        hl:SetTexture("Interface\\QuestFrame\\UI-QuestTitleHighlight")
        if hl.SetBlendMode then hl:SetBlendMode("ADD") end
        if hl.SetAlpha then hl:SetAlpha(0.35) end

        local leftText = row:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        leftText:SetPoint("LEFT", row, "LEFT", 4, 0)
        leftText:SetPoint("RIGHT", row, "RIGHT", -105, 0)
        leftText:SetJustifyH("LEFT")
        row.leftText = leftText

        local rightText = row:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        rightText:SetPoint("RIGHT", row, "RIGHT", -4, 0)
        rightText:SetWidth(100)
        rightText:SetJustifyH("RIGHT")
        row.rightText = rightText

        local craftAllBtn = CreateFrame("Button", "AzerothFriendInspectorRow" .. i .. "CraftAll", row, "UIPanelButtonTemplate")
        AF_SetSize(craftAllBtn, 32, 18)
        craftAllBtn:SetPoint("RIGHT", row, "RIGHT", -2, 0)
        craftAllBtn:SetText("All")
        craftAllBtn:SetScript("OnClick", function()
            local d = this:GetParent().rowData
            local maxQty = (d and d.recipeData and tonumber(d.recipeData.craftable)) or 1
            if maxQty < 1 then maxQty = 1 end
            TriggerCraftQty(this, maxQty)
        end)
        craftAllBtn:Hide()
        row.craftAllBtn = craftAllBtn

        local craft5Btn = CreateFrame("Button", "AzerothFriendInspectorRow" .. i .. "Craft5", row, "UIPanelButtonTemplate")
        AF_SetSize(craft5Btn, 26, 18)
        craft5Btn:SetPoint("RIGHT", craftAllBtn, "LEFT", -2, 0)
        craft5Btn:SetText("5")
        craft5Btn:SetScript("OnClick", function() TriggerCraftQty(this, 5) end)
        craft5Btn:Hide()
        row.craft5Btn = craft5Btn

        local craft1Btn = CreateFrame("Button", "AzerothFriendInspectorRow" .. i .. "Craft1", row, "UIPanelButtonTemplate")
        AF_SetSize(craft1Btn, 26, 18)
        craft1Btn:SetPoint("RIGHT", craft5Btn, "LEFT", -2, 0)
        craft1Btn:SetText("1")
        craft1Btn:SetScript("OnClick", function() TriggerCraftQty(this, 1) end)
        craft1Btn:Hide()
        row.craft1Btn = craft1Btn

        row:SetScript("OnEnter", function() ShowRowTooltip(this) end)
        row:SetScript("OnLeave", function() if GameTooltip then GameTooltip:Hide() end end)
        row:SetScript("OnClick", function()
            if activeMode == "craft" then
                if this.rowData and this.rowData.recipeData then
                    local st = ActiveState()
                    local botName = st and (st.name or st.guid)
                    local r = this.rowData.recipeData
                    local ref = (r.spell and r.spell > 0) and tostring(r.spell) or tostring(r.name or "")
                    if botName and ref ~= "" then
                        SendBotRunCommand(botName, "craft", ref .. ",1")
                    end
                end
            else
                OpenRowContextMenu(this.rowData)
            end
        end)

        row:Hide()
        rowPool[i] = row
    end
end

local function CreateInspectorFrame()
    if inspectorFrame then return end
    inspectorFrame = CreateFrame("Frame", "AzerothFriendInspectorFrame", UIParent)
    AF_SetSize(inspectorFrame, 560, 420)
    inspectorFrame:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
    inspectorFrame:SetFrameStrata("DIALOG")
    inspectorFrame:SetMovable(true)
    inspectorFrame:EnableMouse(true)
    if inspectorFrame.RegisterForDrag then
        inspectorFrame:RegisterForDrag("LeftButton")
        inspectorFrame:SetScript("OnDragStart", function() this:StartMoving() end)
        inspectorFrame:SetScript("OnDragStop", function() this:StopMovingOrSizing() end)
    end
    if inspectorFrame.SetBackdrop then
        inspectorFrame:SetBackdrop({
            bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background",
            edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
            tile = true, tileSize = 16, edgeSize = 16,
            insets = { left = 4, right = 4, top = 4, bottom = 4 },
        })
        inspectorFrame:SetBackdropColor(0.06, 0.07, 0.10, 0.62)
        inspectorFrame:SetBackdropBorderColor(0.38, 0.44, 0.55, 0.85)
    end
    inspectorFrame:Hide()

    local title = inspectorFrame:CreateFontString("AzerothFriendInspectorTitle", "OVERLAY", "GameFontNormalLarge")
    title:SetPoint("TOPLEFT", inspectorFrame, "TOPLEFT", 14, -12)
    title:SetText("AzerothFriend Companion Inspector")

    statusText = inspectorFrame:CreateFontString("AzerothFriendInspectorStatus", "OVERLAY", "GameFontHighlightSmall")
    statusText:SetPoint("TOPLEFT", inspectorFrame, "TOPLEFT", 14, -34)
    statusText:SetPoint("TOPRIGHT", inspectorFrame, "TOPRIGHT", -32, -34)
    statusText:SetJustifyH("LEFT")
    statusText:SetText("No companion selected")

    local headerDiv = inspectorFrame:CreateTexture(nil, "ARTWORK")
    headerDiv:SetHeight(1)
    headerDiv:SetPoint("TOPLEFT", inspectorFrame, "TOPLEFT", 14, -49)
    headerDiv:SetPoint("TOPRIGHT", inspectorFrame, "TOPRIGHT", -14, -49)
    headerDiv:SetTexture(0.30, 0.62, 1.00, 0.45)

    local closeBtn = CreateFrame("Button", "AzerothFriendInspectorCloseBtn", inspectorFrame, "UIPanelCloseButton")
    closeBtn:SetPoint("TOPRIGHT", inspectorFrame, "TOPRIGHT", -4, -4)
    closeBtn:SetScript("OnClick", function() inspectorFrame:Hide() end)

    local function MakeModeBtn(name, label, mode, xOff)
        local b = CreateFrame("Button", name, inspectorFrame, "UIPanelButtonTemplate")
        AF_SetSize(b, 104, 22)
        b:SetPoint("TOPLEFT", inspectorFrame, "TOPLEFT", xOff, -54)
        b:SetText(label)
        b:SetScript("OnClick", function()
            activeMode = mode
            RefreshInspectorUI()
            if mode == "gear" then AFRequestCompanionGear()
            elseif mode == "bags" then AFRequestCompanionBags()
            elseif mode == "craft" then AFRequestCompanionCraft()
            else AFRequestCompanionDiag() end
        end)
        modeButtons[mode] = b
    end
    MakeModeBtn("AzerothFriendInspectorModeGear", "Gear (19)", "gear", 14)
    MakeModeBtn("AzerothFriendInspectorModeBags", "Bags", "bags", 122)
    MakeModeBtn("AzerothFriendInspectorModeCraft", "Crafting", "craft", 230)
    MakeModeBtn("AzerothFriendInspectorModeDiag", "Diagnostics", "diag", 338)

    refreshBtn = CreateFrame("Button", "AzerothFriendInspectorRefreshBtn", inspectorFrame, "UIPanelButtonTemplate")
    AF_SetSize(refreshBtn, 80, 22)
    refreshBtn:SetPoint("TOPRIGHT", inspectorFrame, "TOPRIGHT", -16, -54)
    refreshBtn:SetText("Refresh")
    refreshBtn:SetScript("OnClick", function()
        if activeMode == "gear" then AFRequestCompanionGear()
        elseif activeMode == "bags" then AFRequestCompanionBags()
        elseif activeMode == "craft" then AFRequestCompanionCraft()
        else AFRequestCompanionDiag() end
    end)

    local scrollBg = CreateFrame("Frame", nil, inspectorFrame)
    scrollBg:SetPoint("TOPLEFT", inspectorFrame, "TOPLEFT", 14, -82)
    scrollBg:SetPoint("BOTTOMRIGHT", inspectorFrame, "BOTTOMRIGHT", -14, 38)
    if scrollBg.SetBackdrop then
        scrollBg:SetBackdrop({
            bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
            edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
            tile = true, tileSize = 10, edgeSize = 10,
            insets = { left = 2, right = 2, top = 2, bottom = 2 },
        })
        scrollBg:SetBackdropColor(0.05, 0.06, 0.09, 0.52)
        scrollBg:SetBackdropBorderColor(0.38, 0.44, 0.55, 0.85)
    end

    scrollFrame = CreateFrame("ScrollFrame", "AzerothFriendInspectorScroll", inspectorFrame, "UIPanelScrollFrameTemplate")
    scrollFrame:SetPoint("TOPLEFT", scrollBg, "TOPLEFT", 6, -6)
    scrollFrame:SetPoint("BOTTOMRIGHT", scrollBg, "BOTTOMRIGHT", -24, 6)
    scrollFrame:SetFrameLevel(scrollBg:GetFrameLevel() + 1)

    scrollChild = CreateFrame("Frame", "AzerothFriendInspectorScrollChild", scrollFrame)
    AF_SetSize(scrollChild, 500, 280)
    if scrollFrame.SetScrollChild then
        scrollFrame:SetScrollChild(scrollChild)
    end

    bodyText = scrollChild:CreateFontString("AzerothFriendInspectorBody", "OVERLAY", "GameFontHighlightSmall")
    bodyText:SetPoint("TOPLEFT", scrollChild, "TOPLEFT", 4, -4)
    bodyText:SetWidth(490)
    if bodyText.SetJustifyH then bodyText:SetJustifyH("LEFT") end
    if bodyText.SetJustifyV then bodyText:SetJustifyV("TOP") end

    CreateRowPool()
    AF_EnableMouseWheelScroll(scrollFrame, 36, { scrollChild })

    prevPageBtn = CreateFrame("Button", "AzerothFriendInspectorPrevPageBtn", inspectorFrame, "UIPanelButtonTemplate")
    AF_SetSize(prevPageBtn, 86, 22)
    prevPageBtn:SetPoint("BOTTOMLEFT", inspectorFrame, "BOTTOMLEFT", 14, 12)
    prevPageBtn:SetText("< Prev Page")
    prevPageBtn:SetScript("OnClick", function() AFPrevBagPage() end)

    nextPageBtn = CreateFrame("Button", "AzerothFriendInspectorNextPageBtn", inspectorFrame, "UIPanelButtonTemplate")
    AF_SetSize(nextPageBtn, 86, 22)
    nextPageBtn:SetPoint("LEFT", prevPageBtn, "RIGHT", 8, 0)
    nextPageBtn:SetText("Next Page >")
    nextPageBtn:SetScript("OnClick", function() AFNextBagPage() end)

    pageLabelText = inspectorFrame:CreateFontString("AzerothFriendInspectorPageLabel", "OVERLAY", "GameFontHighlightSmall")
    pageLabelText:SetPoint("LEFT", nextPageBtn, "RIGHT", 12, 0)
    pageLabelText:SetText("")

    RefreshInspectorUI()
end

function AFShowInspector(mode)
    CreateInspectorFrame()
    if mode == "gear" or mode == "bags" or mode == "craft" or mode == "diag" then
        activeMode = mode
    end
    inspectorFrame:Show()
    RefreshInspectorUI()
    if activeMode == "gear" then AFRequestCompanionGear()
    elseif activeMode == "bags" then AFRequestCompanionBags()
    elseif activeMode == "craft" then AFRequestCompanionCraft()
    else AFRequestCompanionDiag() end
end

local initFrame = CreateFrame("Frame", "AzerothFriendInspectorInitFrame")
initFrame:RegisterEvent("ADDON_LOADED")
initFrame:SetScript("OnEvent", function()
    if event == "ADDON_LOADED" and arg1 == "AzerothFriendUI" then
        CreateInspectorFrame()
        if initFrame.UnregisterEvent then
            initFrame:UnregisterEvent("ADDON_LOADED")
        end
    end
end)

SLASH_AZEROTHFRIEND_INSPECTOR1 = "/afinspect"
SLASH_AZEROTHFRIEND_INSPECTOR2 = "/afi"
SlashCmdList["AZEROTHFRIEND_INSPECTOR"] = function(msg)
    local cmd = string.lower(Trim(msg or ""))
    if cmd == "gear" or cmd == "bags" or cmd == "craft" or cmd == "diag" then
        AFShowInspector(cmd)
    elseif inspectorFrame and inspectorFrame:IsShown() then
        inspectorFrame:Hide()
    else
        AFShowInspector(activeMode)
    end
end
