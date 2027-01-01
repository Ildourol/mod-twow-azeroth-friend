-- AzerothFriendNext: Transport.lua (V6 Reliability Hardening)
-- Structured command lifecycle, priority FIFO queue (emergency preempts normal),
-- command expiry/cancellation, per-bot inspection isolation, and accurate
-- FRIEND_ORDER_RESULT stage parsing (accepted/arrived vs declined/failed/interrupted).
-- Never replays cancelled, expired, or failed mutations automatically.

local Transport = {
    MIN_SEND_INTERVAL_SEC = 0.25,
    MAX_SEND_QUEUE = 12,
    MAX_AFUI_BYTES = 200,
    DEFAULT_TTL_SEC = 30,
    _lastSendAt = 0,
    _nextIntentId = 1,
    _queue = {},
    _history = {},
    _maxHistory = 100,
    _initialized = false,
}

AFN.Transport = Transport

local function PushHistory(rec)
    table.insert(Transport._history, rec)
    while table.getn(Transport._history) > Transport._maxHistory do
        table.remove(Transport._history, 1)
    end
end

function Transport.SanitizeBotName(raw, allowSelector)
    local name = AFN.Compat.Trim(tostring(raw or ""))
    if name == "" or string.len(name) > 32 then
        return nil
    end
    if allowSelector and (name == "@all" or name == "@tank" or name == "@heal" or name == "@dps" or name == "@melee" or name == "@ranged") then
        return name
    end
    if AFN.Compat.StartsWith(name, "@") then
        return nil
    end
    if string.find(name, "[%s%c|;\"'%%]") then
        return nil
    end
    return name
end

local function CanSendNow()
    local now = AFN.Compat.Now()
    -- Handle clock reset safely (if now < _lastSendAt, allow send and reset baseline).
    if now > 0 and Transport._lastSendAt > 0 and now >= Transport._lastSendAt then
        return (now - Transport._lastSendAt) >= Transport.MIN_SEND_INTERVAL_SEC
    end
    return true
end

local function PruneExpired()
    local now = AFN.Compat.Now()
    if now <= 0 then
        return 0
    end
    local pruned = 0
    local i
    for i = table.getn(Transport._queue), 1, -1 do
        local item = Transport._queue[i]
        if item.expiresAt and item.expiresAt > 0 and now >= item.expiresAt then
            item.status = "expired"
            PushHistory(item)
            AFN.Store.RecordAction(item.kind, item.botName, item.cmd, "expired", "local_intent")
            table.remove(Transport._queue, i)
            pruned = pruned + 1
        end
    end
    return pruned
end

local function TransmitNow(item)
    local ok, err = AFN.Compat.SendChat(item.cmd, "SAY")
    local now = AFN.Compat.Now()
    if not ok then
        item.status = "failed"
        item.error = tostring(err or "send_failed")
        PushHistory(item)
        AFN.Store.RecordAction(item.kind, item.botName, item.cmd, "failed:" .. item.error, "local_intent")
        return false, item.error
    end
    Transport._lastSendAt = now
    item.status = "transmitted"
    item.sentAt = now
    PushHistory(item)
    if AFN.Diagnostics then
        AFN.Diagnostics.MarkRequestSent()
    end
    AFN.Store.AddPendingIntent(item.id, item.cmd, item.botName)
    AFN.Store.RecordAction(item.kind, item.botName, item.cmd, "sent_unconfirmed", "local_intent")
    if AFN.SessionRecorder then
        AFN.SessionRecorder.Record(item.isMutation and "mutation_sent" or "query_sent", item.cmd)
    end
    return true, item.id
end

local function ScheduleDrain()
    if AFN.Scheduler and table.getn(Transport._queue) > 0 then
        AFN.Scheduler.After(Transport.MIN_SEND_INTERVAL_SEC, Transport.DrainQueue, "transport_drain")
    end
end

function Transport.DrainQueue()
    PruneExpired()
    if table.getn(Transport._queue) == 0 then
        return 0
    end
    if not CanSendNow() then
        ScheduleDrain()
        return 0
    end
    -- Queue is kept sorted by priority (emergency first, then FIFO).
    local item = table.remove(Transport._queue, 1)
    if item then
        TransmitNow(item)
    end
    if table.getn(Transport._queue) > 0 then
        ScheduleDrain()
    end
    return 1
end

function Transport.CancelQueuedForTarget(botName, reason)
    local target = tostring(botName or "")
    local isAll = (target == "@all" or target == "")
    local cancelled = 0
    local i
    for i = table.getn(Transport._queue), 1, -1 do
        local item = Transport._queue[i]
        if item.isMutation and item.priority ~= "emergency" and (isAll or item.botName == target) then
            item.status = "cancelled"
            item.error = tostring(reason or "preempted_by_stop")
            PushHistory(item)
            AFN.Store.RecordAction(item.kind, item.botName, item.cmd, "cancelled", "local_intent")
            table.remove(Transport._queue, i)
            cancelled = cancelled + 1
        end
    end
    return cancelled
end

function Transport.CancelIntent(intentId)
    local i
    for i = table.getn(Transport._queue), 1, -1 do
        local item = Transport._queue[i]
        if item.id == intentId then
            item.status = "cancelled"
            item.error = "user_cancelled"
            PushHistory(item)
            AFN.Store.RecordAction(item.kind, item.botName, item.cmd, "cancelled", "local_intent")
            table.remove(Transport._queue, i)
            return true
        end
    end
    return false
end

function Transport.SendDotCommand(rawCmd, kind, botName, isMutation, opts)
    opts = opts or {}
    local cmd = AFN.Compat.Trim(tostring(rawCmd or ""))
    if cmd == "" or not AFN.Compat.StartsWith(cmd, ".af ") then
        return false, "invalid_command"
    end
    if string.len(cmd) > 250 or string.find(cmd, "[\r\n%z]") then
        return false, "invalid_command_length_or_chars"
    end

    PruneExpired()
    local now = AFN.Compat.Now()
    local priority = (opts.priority == "emergency") and "emergency" or "normal"
    local ttl = tonumber(opts.ttlSec) or Transport.DEFAULT_TTL_SEC
    local id = "req-" .. tostring(Transport._nextIntentId)
    Transport._nextIntentId = Transport._nextIntentId + 1

    local item = {
        id = id,
        cmd = cmd,
        kind = tostring(kind or "command"),
        botName = tostring(botName or ""),
        isMutation = (isMutation == true),
        priority = priority,
        createdAt = now,
        expiresAt = (now > 0 and ttl > 0) and (now + ttl) or 0,
        status = "requested",
        error = nil,
    }

    -- Emergency stop preempts unsent conflicting mutations for the same bot/@all.
    if priority == "emergency" then
        Transport.CancelQueuedForTarget(item.botName, "preempted_by_emergency_stop")
    end

    if CanSendNow() and table.getn(Transport._queue) == 0 then
        return TransmitNow(item)
    end

    -- Bounded queue with reserved slot for emergency commands.
    if table.getn(Transport._queue) >= Transport.MAX_SEND_QUEUE then
        if priority == "emergency" then
            -- Evict the lowest-priority (last non-emergency) queued item.
            local evicted = false
            local i
            for i = table.getn(Transport._queue), 1, -1 do
                if Transport._queue[i].priority ~= "emergency" then
                    local drop = table.remove(Transport._queue, i)
                    drop.status = "cancelled"
                    drop.error = "evicted_for_emergency"
                    PushHistory(drop)
                    evicted = true
                    break
                end
            end
            if not evicted then
                item.status = "rejected"
                item.error = "queue_full"
                PushHistory(item)
                return false, "queue_full"
            end
        else
            item.status = "rejected"
            item.error = "queue_full"
            PushHistory(item)
            AFN.Store.AddNotification("warn", "transport", "Request queue full; wait briefly before resending.")
            return false, "queue_full"
        end
    end

    item.status = "queued"
    if priority == "emergency" then
        -- Insert after existing emergency items, ahead of all normal items.
        local insertPos = 1
        while insertPos <= table.getn(Transport._queue) and Transport._queue[insertPos].priority == "emergency" do
            insertPos = insertPos + 1
        end
        table.insert(Transport._queue, insertPos, item)
    else
        table.insert(Transport._queue, item)
    end
    AFN.Store.RecordAction(item.kind, item.botName, item.cmd, "queued", "local_intent")
    ScheduleDrain()
    return true, id
end

function Transport.GetQueueSnapshot()
    PruneExpired()
    local now = AFN.Compat.Now()
    local oldestAge = 0
    if table.getn(Transport._queue) > 0 and now > 0 then
        local i
        for i = 1, table.getn(Transport._queue) do
            local age = now - (Transport._queue[i].createdAt or now)
            if age > oldestAge then
                oldestAge = age
            end
        end
    end
    return {
        depth = table.getn(Transport._queue),
        maxDepth = Transport.MAX_SEND_QUEUE,
        oldestAgeSec = oldestAge,
        items = AFN.Compat.ShallowCopy(Transport._queue),
    }
end

function Transport.SendAfui(subcommand)
    local payload = AFN.Compat.Trim(tostring(subcommand or ""))
    if payload == "" or string.len(payload) > Transport.MAX_AFUI_BYTES then
        return false, "invalid_payload"
    end
    -- Never send to GUILD when not in a guild (causes "You are not in a guild." chat spam).
    local channel = nil
    if AFN.Store.observed.inRaid then
        channel = "RAID"
    elseif AFN.Store.observed.inGroup then
        channel = "PARTY"
    elseif type(IsInGuild) == "function" and IsInGuild() then
        channel = "GUILD"
    end
    if not channel then
        return false, "no_addon_channel"
    end
    local ok, err = AFN.Compat.SendAddon("AFUI", payload, channel)
    if ok and AFN.Diagnostics then
        AFN.Diagnostics.MarkRequestSent()
    end
    return ok, err
end

function Transport.Handshake()
    local ok = Transport.SendAfui("HELLO")
    if ok then
        Transport.SendAfui("LIST")
    end
end

function Transport.RequestRoster(allowSayFallback)
    local ok = Transport.SendAfui("LIST")
    if not ok then
        if allowSayFallback then
            return Transport.SendDotCommand(".af bots", "roster", "", false)
        end
        return false, "no_addon_channel"
    end
    return true
end

function Transport.GetTargetedBotName()
    if type(UnitExists) ~= "function" or not UnitExists("target") then
        return nil
    end
    if type(UnitIsUnit) == "function" and UnitIsUnit("player", "target") then
        return nil
    end
    if type(UnitIsPlayer) == "function" and not UnitIsPlayer("target") then
        return nil
    end
    if type(UnitIsFriend) == "function" and not UnitIsFriend("player", "target") then
        return nil
    end
    if type(UnitName) ~= "function" then
        return nil
    end
    local name = UnitName("target")
    return Transport.SanitizeBotName(name, false)
end

-- Resolves target bot: explicit argument > live friendly player target > selected bot.
function Transport.ResolveTargetBot(explicitName)
    if explicitName and AFN.Compat.Trim(tostring(explicitName)) ~= "" then
        local safe = Transport.SanitizeBotName(explicitName, false)
        if safe then
            return safe, "explicit"
        end
    end
    local targeted = Transport.GetTargetedBotName()
    if targeted then
        return targeted, "target"
    end
    local selected = Transport.SanitizeBotName(AFN.Store.GetSelectedBot(), false)
    if selected then
        return selected, "selected"
    end
    return nil, "none"
end

function Transport.RequestBrain(botName)
    local bot = Transport.ResolveTargetBot(botName)
    if not bot then
        AFN.Store.AddNotification("warn", "brain", AFN.L("ERR_NO_BOT_SELECTED"))
        return false, "no_bot"
    end
    return Transport.SendDotCommand(".af aimmo brain " .. bot, "brain_sync", bot, false)
end

function Transport.RequestRelationships(botName)
    local bot = Transport.ResolveTargetBot(botName)
    if not bot then
        return false, "no_bot"
    end
    return Transport.SendDotCommand(".af aimmo relationship " .. bot, "rel_sync", bot, false)
end

function Transport.RequestDiary(botName, filter)
    local bot = Transport.ResolveTargetBot(botName)
    if not bot then
        return false, "no_bot"
    end
    local cmd = ".af aimmo diary " .. bot
    if filter and AFN.Compat.Trim(filter) ~= "" then
        cmd = cmd .. " " .. AFN.Compat.EscapeSingleLine(AFN.Compat.Trim(filter), 40)
    end
    return Transport.SendDotCommand(cmd, "diary_sync", bot, false)
end

function Transport.SetAutonomyLevel(botName, level)
    local bot = Transport.ResolveTargetBot(botName)
    if not bot then
        AFN.Store.AddNotification("warn", "brain", AFN.L("ERR_NO_BOT_SELECTED"))
        return false, "no_bot"
    end
    local lvl = tostring(level or "")
    return Transport.SendDotCommand(".af aimmo autonomy " .. bot .. " " .. lvl, "autonomy_set", bot, true)
end

function Transport.QuickAction(action, botName)
    if action == "regroup" then
        return Transport.SendDotCommand(".af order @all follow", "regroup", "@all", true)
    end
    local bot = Transport.ResolveTargetBot(botName)
    if not bot then
        AFN.Store.AddNotification("warn", "command", AFN.L("ERR_NO_BOT_SELECTED"))
        return false, "no_bot"
    end
    if action == "stop" then
        return Transport.SendDotCommand(".af cancel " .. bot .. " all", "emergency_stop", bot, true, { priority = "emergency" })
    elseif action == "claim" or action == "release" then
        return Transport.SendDotCommand(".af " .. action .. " " .. bot, action, bot, true)
    elseif action == "follow" or action == "stay" or action == "attack" or action == "status" then
        return Transport.SendDotCommand(".af bot " .. bot .. " " .. action, "quick_" .. action, bot, action ~= "status")
    end
    return false, "unsupported_quick_action"
end

-- Parses leading outcome stage from FRIEND_ORDER_RESULT: "<stage> <action> <detail>"
function Transport.ParseOrderResultStage(body)
    local _, _, stage = string.find(AFN.Compat.Trim(tostring(body or "")), "^([A-Za-z_]+)")
    local s = string.lower(tostring(stage or ""))
    if s == "accepted" or s == "arrived" then
        return "confirmed", "info"
    elseif s == "declined" or s == "failed" or s == "interrupted" then
        return s, "warn"
    end
    return "observed", "info"
end

-- Isolated per-companion identity key for character inspections.
function Transport.InspectionKey(botGuid, botName)
    if botGuid and tonumber(botGuid) and tonumber(botGuid) > 0 then
        return "guid:" .. tostring(botGuid)
    end
    local name = AFN.Compat.Trim(tostring(botName or ""))
    if name ~= "" then
        return "name:" .. string.lower(name)
    end
    return "unknown"
end

function Transport.OnSystemMessage(msg)
    if type(msg) ~= "string" or msg == "" then
        return
    end
    if AFN.Compat.StartsWith(msg, "[AF1] ") then
        local complete, tag, botGuid, botName, body = AFN.Protocol.FeedAf1Line(msg)
        if complete then
            AFN.Store.server.lastSyncAt = AFN.Compat.Now()
            AFN.Store.server.lastSyncText = AFN.Compat.TimestampStr()
            AFN.Store.SetConnection("connected")
            if botName and botName ~= "" and botGuid and tonumber(botGuid) and tonumber(botGuid) > 0 then
                AFN.Store.UpsertBot(botName, { guid = tonumber(botGuid) })
            end
            if AFN.Diagnostics then
                AFN.Diagnostics.MarkResponseReceived()
            end
            if tag == "FRIEND_AIMMO" then
                AFN.Protocol.ApplyAimmoPayload(botName, body)
            elseif tag == "FRIEND_ERROR" then
                AFN.Store.AddNotification("error", "server", AFN.Compat.EscapeSingleLine(body, 220))
                AFN.Store.RecordAction("server_error", botName or "", body, "error", "server")
            elseif tag == "FRIEND_THOUGHT" then
                AFN.Store.AddDialogue(botName or "Companion", "thought", body, "event", botName)
            elseif tag == "FRIEND_GEAR" or tag == "FRIEND_BAGS" or tag == "FRIEND_CRAFT" or tag == "FRIEND_CHOICES" or tag == "FRIEND_PLANNER_DIAG" then
                -- V6 3.3: Strictly key inspections by companion identity (never overwrite Bot B with Bot A).
                AFN.Store.server.inspectionsByBot = AFN.Store.server.inspectionsByBot or {}
                local botKey = Transport.InspectionKey(botGuid, botName)
                if not AFN.Store.server.inspectionsByBot[botKey] then
                    AFN.Store.server.inspectionsByBot[botKey] = {}
                end
                AFN.Store.server.inspectionsByBot[botKey][tag] = {
                    bot = botName or "",
                    guid = botGuid,
                    rawBody = string.sub(tostring(body or ""), 1, 4096),
                    body = AFN.Compat.EscapeSingleLine(body, 1200),
                    ts = AFN.Compat.TimestampStr(),
                    receivedAt = AFN.Compat.Now(),
                }
                AFN.Store.MarkDirty("character")
            elseif tag == "FRIEND_ORDER_RESULT" then
                local status, sev = Transport.ParseOrderResultStage(body)
                AFN.Store.RecordAction("order_result", botName or "", body, status, "server")
                AFN.Store.AddNotification(sev, "order", AFN.Compat.EscapeSingleLine(body, 180))
            else
                AFN.Events.Emit("TELEMETRY_" .. tostring(tag), botGuid, botName, body)
            end
        end
    end
end

function Transport.OnAddonMessage(prefix, msg, channel, sender)
    AFN.Protocol.HandleAddonMessage(prefix, msg, channel, sender)
end

local _origChatFrameOnEvent = nil

local function InstallChatFilter()
    if _origChatFrameOnEvent or type(ChatFrame_OnEvent) ~= "function" then
        return
    end
    _origChatFrameOnEvent = ChatFrame_OnEvent
    ChatFrame_OnEvent = function(ev)
        if ev == "CHAT_MSG_SYSTEM" and type(arg1) == "string" and AFN.Compat.StartsWith(arg1, "[AF1] ") then
            return
        end
        return _origChatFrameOnEvent(ev)
    end
end

local function RemoveChatFilter()
    if _origChatFrameOnEvent then
        ChatFrame_OnEvent = _origChatFrameOnEvent
        _origChatFrameOnEvent = nil
    end
end

function Transport.Enable()
    AFN.Events.OffOwner(Transport)
    InstallChatFilter()
    AFN.Events.RegisterWoWEvent("CHAT_MSG_SYSTEM")
    AFN.Events.RegisterWoWEvent("CHAT_MSG_ADDON")
    AFN.Events.On("WOW_CHAT_MSG_SYSTEM", function(msg)
        Transport.OnSystemMessage(msg)
    end, Transport)
    AFN.Events.On("WOW_CHAT_MSG_ADDON", function(prefix, msg, channel, sender)
        Transport.OnAddonMessage(prefix, msg, channel, sender)
    end, Transport)
    Transport._initialized = true
end

function Transport.Disable()
    RemoveChatFilter()
    AFN.Events.OffOwner(Transport)
    AFN.Protocol.ResetBuffers()
    Transport._queue = {}
    if AFN.Scheduler then
        AFN.Scheduler.CancelByKey("transport_drain")
    end
end

AFN.RegisterModule("Transport", {
    Enable = Transport.Enable,
    Disable = Transport.Disable,
})
