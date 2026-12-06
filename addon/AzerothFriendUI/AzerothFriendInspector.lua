-- ============================================================================
-- AzerothFriendInspector.lua
-- AF-B02: Action results (requested/rejected/dispatched/completed + reasons)
--         & non-secret native provider diagnostics.
-- AF-B03: Read-only companion gear (19 slots) & paginated bags inspector.
-- Vanilla Lua 5.0 / Interface 11200 (Turtle WoW 1.18.1). Pure 7-bit ASCII.
-- ============================================================================

local DEFAULT_BAG_PAGE_SIZE = 16
local MAX_BAG_PAGE_SIZE = 24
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
local activeMode = "gear" -- "diag" | "gear" | "bags"

local inspectorFrame, statusText, bodyText, scrollFrame, scrollChild
local modeButtons = {}
local prevPageBtn, nextPageBtn, pageLabelText, refreshBtn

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

function AFFormatGearText(botKey)
    local st = botKey and botStates[NormalizeKey(botKey)] or ActiveState()
    if not st then
        return COLORS.MUTED .. "Select a companion to inspect equipped gear." .. COLORS.RESET
    end

    local g = st.gear
    local out = {}
    table.insert(out, COLORS.HEADER .. "Companion Gear (Read-Only): " .. tostring(st.name or st.guid or "Companion") .. COLORS.RESET)
    table.insert(out, string.format(
        "%sEquipped:%s %d/19  |  %sDurability:%s %d%%  |  %sBroken:%s %d",
        COLORS.LABEL, COLORS.RESET, tonumber(g.equipped) or 0,
        COLORS.LABEL, COLORS.RESET, tonumber(g.durability) or 100,
        COLORS.LABEL, COLORS.RESET, tonumber(g.broken) or 0))
    table.insert(out, COLORS.MUTED .. string.rep("-", 52) .. COLORS.RESET)

    local count = table.getn(g.slots)
    if count == 0 then
        table.insert(out, COLORS.MUTED .. "No gear data received yet. Click Refresh or run .azerothfriend gear <name>." .. COLORS.RESET)
        return table.concat(out, "\n")
    end

    for i = 1, count do
        local s = g.slots[i]
        local label = tostring(s.label or ("Slot " .. tostring(s.slot or i)))
        if not s.entry or s.entry == 0 then
            table.insert(out, COLORS.LABEL .. "  " .. label .. ": " .. COLORS.MUTED .. "(empty)" .. COLORS.RESET)
        else
            local dur = ""
            if s.maxdur and s.maxdur > 0 then
                local dCol = (s.dur == 0) and COLORS.ALERT or COLORS.MUTED
                dur = dCol .. string.format(" [dur %d/%d]", s.dur or 0, s.maxdur) .. COLORS.RESET
            end
            table.insert(out,
                COLORS.LABEL .. "  " .. label .. ": " .. COLORS.RESET ..
                QualityColoredName(s.name, s.quality) ..
                COLORS.MUTED .. string.format(" (id=%d ilvl=%d)", s.entry, tonumber(s.ilvl) or 0) .. COLORS.RESET ..
                dur)
        end
    end
    return table.concat(out, "\n")
end

function AFFormatBagsText(botKey)
    local st = botKey and botStates[NormalizeKey(botKey)] or ActiveState()
    if not st then
        return COLORS.MUTED .. "Select a companion to inspect bags." .. COLORS.RESET
    end

    local b = st.bags
    local out = {}
    table.insert(out, COLORS.HEADER .. "Companion Bags (Read-Only): " .. tostring(st.name or st.guid or "Companion") .. COLORS.RESET)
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
    table.insert(out, COLORS.MUTED .. string.rep("-", 52) .. COLORS.RESET)

    local iCount = table.getn(b.items)
    if iCount == 0 then
        table.insert(out, COLORS.MUTED .. "No bag page received yet. Click Refresh or run .azerothfriend bags <name>." .. COLORS.RESET)
        return table.concat(out, "\n")
    end

    for i = 1, iCount do
        local item = b.items[i]
        local slotTag = string.format("  Bag %d Slot %02d: ", tonumber(item.bag) or 0, tonumber(item.slot) or i)
        if not item.entry or item.entry == 0 then
            table.insert(out, COLORS.LABEL .. slotTag .. COLORS.MUTED .. "(empty)" .. COLORS.RESET)
        else
            local qty = (item.count and item.count > 1) and (COLORS.VALUE .. " x" .. tostring(item.count) .. COLORS.RESET) or ""
            table.insert(out,
                COLORS.LABEL .. slotTag .. COLORS.RESET ..
                QualityColoredName(item.name, item.quality) ..
                qty ..
                COLORS.MUTED .. string.format(" (id=%d ilvl=%d)", item.entry, tonumber(item.ilvl) or 0) .. COLORS.RESET)
        end
    end
    return table.concat(out, "\n")
end

local function RefreshInspectorUI()
    if not inspectorFrame then return end
    local st = ActiveState()
    if statusText then
        local who = st and tostring(st.name or st.guid or "Companion") or "No companion selected"
        statusText:SetText(who .. "  |  Mode: " .. string.upper(activeMode) .. " (Read-Only)")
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
        text = AFFormatGearText()
    elseif activeMode == "bags" then
        text = AFFormatBagsText()
    else
        text = AFFormatPlannerDiagnosticsText()
    end

    if bodyText then
        bodyText:SetText(text)
        local w = bodyText.GetWidth and bodyText:GetWidth() or 480
        local h = AF_EstimateTextHeight and AF_EstimateTextHeight(text, w, 260) or 280
        bodyText:SetHeight(h)
        if scrollChild then scrollChild:SetHeight(h) end
        AF_SyncScrollFrame(scrollFrame, false)
    end

    if pageLabelText then
        if activeMode == "bags" and st and st.bags then
            pageLabelText:SetText("Page " .. tostring(st.bags.page or 1) .. "/" .. tostring(st.bags.pages or 1))
        else
            pageLabelText:SetText("")
        end
    end
    if prevPageBtn and nextPageBtn then
        if activeMode == "bags" and st and st.bags and (st.bags.pages or 1) > 1 then
            if (st.bags.page or 1) > 1 then prevPageBtn:Enable() else prevPageBtn:Disable() end
            if (st.bags.page or 1) < (st.bags.pages or 1) then nextPageBtn:Enable() else nextPageBtn:Disable() end
        else
            prevPageBtn:Disable()
            nextPageBtn:Disable()
        end
    end
end

local function ParsePlannerDiag(st, body)
    local lines = SplitLines(body)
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

local function ParseGear(st, body)
    local lines = SplitLines(body)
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
            })
        end
    end
    if sawHeader then
        st.gear.slots = slots
        st.gear.updatedAt = GetTime and GetTime() or 0
    end
end

local function ParseBags(st, body)
    local lines = SplitLines(body)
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
            })
        end
    end
    if sawHeader then
        st.bags.containers = containers
        st.bags.items = items
        st.bags.updatedAt = GetTime and GetTime() or 0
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
        local hdr = ParsePipeFields(SplitLines(body)[1] or "")
        local st = FindOrCreateState(envGuid or hdr.guid, envName or hdr.bot)
        if not currentKey then
            currentKey = NormalizeKey(st.guid or st.name)
        end
        ParsePlannerDiag(st, body)
        RefreshInspectorUI()
        return true
    elseif tag == "FRIEND_GEAR" then
        local hdr = ParsePipeFields(SplitLines(body)[1] or "")
        local st = FindOrCreateState(envGuid or hdr.guid, envName or hdr.bot)
        if not currentKey then
            currentKey = NormalizeKey(st.guid or st.name)
        end
        ParseGear(st, body)
        RefreshInspectorUI()
        return true
    elseif tag == "FRIEND_BAGS" then
        local hdr = ParsePipeFields(SplitLines(body)[1] or "")
        local st = FindOrCreateState(envGuid or hdr.guid, envName or hdr.bot)
        if not currentKey then
            currentKey = NormalizeKey(st.guid or st.name)
        end
        ParseBags(st, body)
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

function AFNextBagPage()
    local st = ActiveState()
    if not st then return false end
    local cur = (st.bags and st.bags.page) or 1
    local total = (st.bags and st.bags.pages) or 1
    local nextP = ClampPage(cur + 1, total)
    if nextP == cur then return false end
    return AFRequestCompanionBags(st.guid or st.name, nextP, st.bags.pageSize)
end

function AFPrevBagPage()
    local st = ActiveState()
    if not st then return false end
    local cur = (st.bags and st.bags.page) or 1
    local total = (st.bags and st.bags.pages) or 1
    local prevP = ClampPage(cur - 1, total)
    if prevP == cur then return false end
    return AFRequestCompanionBags(st.guid or st.name, prevP, st.bags.pageSize)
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
        AF_SetSize(b, 120, 22)
        b:SetPoint("TOPLEFT", inspectorFrame, "TOPLEFT", xOff, -54)
        b:SetText(label)
        b:SetScript("OnClick", function()
            activeMode = mode
            RefreshInspectorUI()
            if mode == "gear" then AFRequestCompanionGear()
            elseif mode == "bags" then AFRequestCompanionBags()
            else AFRequestCompanionDiag() end
        end)
        modeButtons[mode] = b
    end
    MakeModeBtn("AzerothFriendInspectorModeGear", "Gear (19)", "gear", 14)
    MakeModeBtn("AzerothFriendInspectorModeBags", "Bags (Paged)", "bags", 140)

    refreshBtn = CreateFrame("Button", "AzerothFriendInspectorRefreshBtn", inspectorFrame, "UIPanelButtonTemplate")
    AF_SetSize(refreshBtn, 80, 22)
    refreshBtn:SetPoint("TOPRIGHT", inspectorFrame, "TOPRIGHT", -16, -54)
    refreshBtn:SetText("Refresh")
    refreshBtn:SetScript("OnClick", function()
        if activeMode == "gear" then AFRequestCompanionGear()
        elseif activeMode == "bags" then AFRequestCompanionBags()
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
    if mode == "diag" and SlashCmdList["AZEROTHFRIEND"] then
        SlashCmdList["AZEROTHFRIEND"]("planner")
        return
    end
    CreateInspectorFrame()
    if mode == "gear" or mode == "bags" then
        activeMode = mode
    end
    inspectorFrame:Show()
    RefreshInspectorUI()
    if activeMode == "gear" then AFRequestCompanionGear()
    elseif activeMode == "bags" then AFRequestCompanionBags()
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
    if cmd == "gear" or cmd == "bags" or cmd == "diag" then
        AFShowInspector(cmd)
    elseif inspectorFrame and inspectorFrame:IsShown() then
        inspectorFrame:Hide()
    else
        AFShowInspector(activeMode)
    end
end
