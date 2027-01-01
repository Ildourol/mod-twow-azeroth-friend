-- AzerothFriendNext: Store.lua
-- Deterministic state store separating:
--   1. server   (authoritative server telemetry with timestamps)
--   2. observed (client-observed game state: zone, group, unit HP/mana)
--   3. local    (user-authored notes, drafts, goals, bookmarks, checklists)
--   4. pending  (sent / unconfirmed intents - NEVER promoted to server truth)

local Store = {
    MAX_ACTION_LOG = 500,
    MAX_DIALOGUE = 200,
    MAX_NOTIFICATIONS = 100,
    _dirty = {},
    server = {
        connected = false,
        lastSyncAt = 0,
        lastSyncText = "never",
        connectionState = "disconnected",
        activeBot = nil,
        bots = {},
        brain = {},
        personality = {},
        needs = {},
        ambitions = {},
        relationships = {},
        learning = {},
        drives = {},
        flags = {},
        options = {},
        budget = {},
        receipts = {},
        diary = {},
        logs = {},
        gates = {},
        inspectionsByBot = {},
        modes = {},
        mind = {},
        world = {},
        provenance = {},
        rollup = {},
        ewma = {},
    },
    observed = {
        zone = "",
        subZone = "",
        x = nil,
        y = nil,
        inCombat = false,
        inGroup = false,
        inRaid = false,
        groupSize = 1,
        targetName = nil,
        targetClass = nil,
        targetHpPct = nil,
        targetManaPct = nil,
        updatedAt = 0,
    },
    notes = {
        selectedBot = nil,
        dialogue = {},
        notifications = {},
        actionLog = {},
        pendingIntents = {},
    },
}

AFN.Store = Store

local function PushCapped(list, entry, cap)
    table.insert(list, entry)
    while table.getn(list) > cap do
        table.remove(list, 1)
    end
end

function Store.MarkDirty(key)
    Store._dirty[tostring(key or "all")] = true
    if AFN.Events and AFN.Events.Emit then
        AFN.Events.Emit("STORE_CHANGED", key or "all")
    end
end

function Store.ConsumeDirty(key)
    local k = tostring(key or "all")
    local d = Store._dirty[k] or Store._dirty["all"]
    Store._dirty[k] = nil
    return d and true or false
end

function Store.ClearAllDirty()
    Store._dirty = {}
end

function Store.SetConnection(state)
    local s = tostring(state or "disconnected")
    if Store.server.connectionState ~= s then
        Store.server.connectionState = s
        Store.server.connected = (s == "connected" or s == "degraded")
        AFN.STATE.connection = s
        Store.MarkDirty("connection")
    end
end

function Store.GetSelectedBot()
    return Store.notes.selectedBot
end

function Store.GetProactiveTip()
    local target = (AFN.Transport and AFN.Transport.GetTargetedBotName) and AFN.Transport.GetTargetedBotName() or nil
    local bot = target or Store.GetSelectedBot()
    if not bot or bot == "" then
        return "Target a companion in-game and click Claim, or click List Bots."
    end
    local rec = Store.server.bots[bot]
    if target and (not rec or not rec.owned) then
        return "Targeted '" .. bot .. "' is unclaimed here. Click Claim to recruit."
    end
    if Store.observed.inCombat then
        return "In combat: use Survey: tactical or Stop AI if needed."
    end
    if Store.server.connectionState ~= "connected" then
        return "Click Refresh or Sync Brain to pull live telemetry for " .. bot .. "."
    end
    return "Ready with " .. bot .. ". Try Dry-Run PB in Combat or adjust Autonomy in Brain."
end

function Store.SetSelectedBot(botName)
    local name = AFN.Compat.Trim(tostring(botName or ""))
    if name == "" then
        Store.notes.selectedBot = nil
    else
        Store.notes.selectedBot = name
    end
    Store.MarkDirty("selectedBot")
end

function Store.UpsertBot(name, fields)
    local key = AFN.Compat.Trim(tostring(name or ""))
    if key == "" then
        return nil
    end
    local existing = Store.server.bots[key]
    if not existing then
        existing = {
            name = key,
            guid = nil,
            class = "UNKNOWN",
            level = nil,
            role = "unknown",
            online = false,
            owned = false,
            claimed = false,
            inParty = false,
            activity = "unknown",
            autonomy = "unknown",
            mood = "unknown",
            hpPct = nil,
            manaPct = nil,
            zone = "",
            freshness = 0,
            provenance = "server",
        }
        Store.server.bots[key] = existing
    end
    if type(fields) == "table" then
        local k, v
        for k, v in pairs(fields) do
            existing[k] = v
        end
    end
    existing.freshness = AFN.Compat.Now()
    Store.MarkDirty("roster")
    return existing
end

function Store.GetBotList()
    local list = {}
    local _, rec
    for _, rec in pairs(Store.server.bots) do
        table.insert(list, rec)
    end
    table.sort(list, function(a, b)
        return string.lower(tostring(a.name)) < string.lower(tostring(b.name))
    end)
    return list
end

function Store.RecordAction(kind, target, summary, status, provenance)
    local entry = {
        ts = AFN.Compat.TimestampStr(),
        now = AFN.Compat.Now(),
        kind = tostring(kind or "action"),
        target = tostring(target or ""),
        summary = AFN.Compat.EscapeSingleLine(summary, 200),
        status = tostring(status or "sent_unconfirmed"),
        provenance = tostring(provenance or "local_intent"),
    }
    PushCapped(Store.notes.actionLog, entry, Store.MAX_ACTION_LOG)
    Store.MarkDirty("actions")
    return entry
end

function Store.AddDialogue(speaker, channel, text, kind, botName)
    local entry = {
        ts = AFN.Compat.TimestampStr(),
        speaker = AFN.Compat.EscapeSingleLine(speaker, 48),
        channel = tostring(channel or "local"),
        text = AFN.Compat.EscapeSingleLine(text, 360),
        kind = tostring(kind or "speech"), -- speech|event|proposal|confirmed|error|draft
        bot = tostring(botName or Store.notes.selectedBot or ""),
        read = false,
    }
    PushCapped(Store.notes.dialogue, entry, Store.MAX_DIALOGUE)
    Store.MarkDirty("dialogue")
    return entry
end

function Store.AddNotification(severity, category, message)
    local sev = tostring(severity or "info")
    local cat = tostring(category or "general")
    local msg = AFN.Compat.EscapeSingleLine(message, 200)
    -- Duplicate suppression against the most recent entry.
    local n = table.getn(Store.notes.notifications)
    if n > 0 then
        local last = Store.notes.notifications[n]
        if last.category == cat and last.message == msg then
            last.count = (last.count or 1) + 1
            last.ts = AFN.Compat.TimestampStr()
            Store.MarkDirty("notifications")
            return last
        end
    end
    local entry = {
        ts = AFN.Compat.TimestampStr(),
        severity = sev,
        category = cat,
        message = msg,
        count = 1,
        dismissed = false,
    }
    PushCapped(Store.notes.notifications, entry, Store.MAX_NOTIFICATIONS)
    Store.MarkDirty("notifications")
    return entry
end

function Store.AddPendingIntent(id, command, botName)
    local entry = {
        id = tostring(id),
        command = tostring(command or ""),
        bot = tostring(botName or ""),
        ts = AFN.Compat.TimestampStr(),
        sentAt = AFN.Compat.Now(),
        status = "sent_unconfirmed",
    }
    PushCapped(Store.notes.pendingIntents, entry, 32)
    Store.MarkDirty("pending")
    return entry
end

function Store.ClearPendingIntents()
    Store.notes.pendingIntents = {}
    Store.MarkDirty("pending")
end

function Store.RefreshObserved()
    local z = AFN.Compat.GetZoneInfo()
    local g = AFN.Compat.GetGroupInfo()
    Store.observed.zone = z.zone
    Store.observed.subZone = z.subZone
    Store.observed.x = z.x
    Store.observed.y = z.y
    Store.observed.inCombat = AFN.Compat.IsInCombat()
    Store.observed.inGroup = g.inParty or g.inRaid
    Store.observed.inRaid = g.inRaid
    Store.observed.groupSize = g.size
    Store.observed.updatedAt = AFN.Compat.Now()
    if type(UnitExists) == "function" and UnitExists("target") then
        Store.observed.targetName = (type(UnitName) == "function") and UnitName("target") or nil
        if type(UnitClass) == "function" then
            local _, ct = UnitClass("target")
            Store.observed.targetClass = ct
        else
            Store.observed.targetClass = nil
        end
        if type(UnitHealth) == "function" and type(UnitHealthMax) == "function" then
            local hp = UnitHealth("target") or 0
            local maxHp = UnitHealthMax("target") or 0
            Store.observed.targetHpPct = (maxHp > 0) and AFN.Compat.Round((hp / maxHp) * 100) or nil
        else
            Store.observed.targetHpPct = nil
        end
        if type(UnitMana) == "function" and type(UnitManaMax) == "function" then
            local mp = UnitMana("target") or 0
            local maxMp = UnitManaMax("target") or 0
            Store.observed.targetManaPct = (maxMp > 0) and AFN.Compat.Round((mp / maxMp) * 100) or nil
        else
            Store.observed.targetManaPct = nil
        end
    else
        Store.observed.targetName = nil
        Store.observed.targetClass = nil
        Store.observed.targetHpPct = nil
        Store.observed.targetManaPct = nil
    end
    Store.MarkDirty("observed")
end
