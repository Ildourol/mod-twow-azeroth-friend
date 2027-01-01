-- AzerothFriendNext: Transport.lua
-- Thin broker layer for verified existing server commands (.af & AFUI).
-- Enforces throttling, input escaping, and explicit sent/unconfirmed tracking.
-- Never replays mutations automatically on reconnect.

local Transport = {
    MIN_SEND_INTERVAL_SEC = 0.25,
    MAX_SEND_QUEUE = 12,
    MAX_AFUI_BYTES = 200,
    _lastSendAt = 0,
    _nextIntentId = 1,
    _queue = {},
    _initialized = false,
}

AFN.Transport = Transport

function Transport.SanitizeBotName(raw)
    local name = AFN.Compat.Trim(tostring(raw or ""))
    if name == "" or string.len(name) > 32 then
        return nil
    end
    -- Reject whitespace, control chars, pipes, or injection characters.
    if string.find(name, "[%s%c|;\"']") then
        return nil
    end
    return name
end

local function CanSendNow()
    local now = AFN.Compat.Now()
    if now > 0 and Transport._lastSendAt > 0 and (now - Transport._lastSendAt) < Transport.MIN_SEND_INTERVAL_SEC then
        return false
    end
    return true
end

local function DrainQueue()
    if table.getn(Transport._queue) == 0 then
        return
    end
    if not CanSendNow() then
        AFN.Scheduler.After(Transport.MIN_SEND_INTERVAL_SEC, DrainQueue, "transport_drain")
        return
    end
    local nextItem = table.remove(Transport._queue, 1)
    if nextItem then
        Transport.SendDotCommand(nextItem.cmd, nextItem.kind, nextItem.botName, nextItem.isMutation)
    end
    if table.getn(Transport._queue) > 0 then
        AFN.Scheduler.After(Transport.MIN_SEND_INTERVAL_SEC, DrainQueue, "transport_drain")
    end
end

function Transport.SendDotCommand(rawCmd, kind, botName, isMutation)
    local cmd = AFN.Compat.Trim(tostring(rawCmd or ""))
    if cmd == "" or not AFN.Compat.StartsWith(cmd, ".af ") then
        return false, "invalid_command"
    end
    if string.len(cmd) > 250 then
        return false, "command_too_long"
    end
    if not CanSendNow() then
        if table.getn(Transport._queue) < Transport.MAX_SEND_QUEUE then
            table.insert(Transport._queue, { cmd = cmd, kind = kind, botName = botName, isMutation = isMutation })
            if AFN.Scheduler then
                AFN.Scheduler.After(Transport.MIN_SEND_INTERVAL_SEC, DrainQueue, "transport_drain")
            end
            return true, "queued"
        end
        AFN.Store.AddNotification("warn", "transport", "Request queue full; wait briefly before resending.")
        return false, "queue_full"
    end

    local ok, err = AFN.Compat.SendChat(cmd, "SAY")
    if not ok then
        AFN.Store.RecordAction(kind or "command", botName or "", cmd, "send_failed:" .. tostring(err), "local_intent")
        return false, err
    end

    Transport._lastSendAt = AFN.Compat.Now()
    local id = "req-" .. tostring(Transport._nextIntentId)
    Transport._nextIntentId = Transport._nextIntentId + 1
    if AFN.Diagnostics then
        AFN.Diagnostics.MarkRequestSent()
    end
    AFN.Store.AddPendingIntent(id, cmd, botName)
    AFN.Store.RecordAction(kind or "command", botName or "", cmd, "sent_unconfirmed", "local_intent")
    if AFN.SessionRecorder then
        AFN.SessionRecorder.Record(isMutation and "mutation_sent" or "query_sent", cmd)
    end
    return true, id
end

function Transport.SendAfui(subcommand)
    local payload = AFN.Compat.Trim(tostring(subcommand or ""))
    if payload == "" or string.len(payload) > Transport.MAX_AFUI_BYTES then
        return false, "invalid_payload"
    end
    local channel = "GUILD"
    if type(IsInGuild) == "function" and not IsInGuild() then
        if AFN.Store.observed.inRaid then
            channel = "RAID"
        elseif AFN.Store.observed.inGroup then
            channel = "PARTY"
        end
    end
    local ok, err = AFN.Compat.SendAddon("AFUI", payload, channel)
    if ok and AFN.Diagnostics then
        AFN.Diagnostics.MarkRequestSent()
    end
    return ok, err
end

function Transport.Handshake()
    Transport.SendAfui("HELLO")
    Transport.SendAfui("LIST")
end

function Transport.RequestRoster()
    local ok = Transport.SendAfui("LIST")
    if not ok then
        return Transport.SendDotCommand(".af bots", "roster", "", false)
    end
    return true
end

function Transport.RequestBrain(botName)
    local bot = Transport.SanitizeBotName(botName or AFN.Store.GetSelectedBot())
    if not bot then
        AFN.Store.AddNotification("warn", "brain", AFN.L("ERR_NO_BOT_SELECTED"))
        return false, "no_bot"
    end
    return Transport.SendDotCommand(".af aimmo brain " .. bot, "brain_sync", bot, false)
end

function Transport.RequestRelationships(botName)
    local bot = Transport.SanitizeBotName(botName or AFN.Store.GetSelectedBot())
    if not bot then
        return false, "no_bot"
    end
    return Transport.SendDotCommand(".af aimmo relationship " .. bot, "rel_sync", bot, false)
end

function Transport.RequestDiary(botName, filter)
    local bot = Transport.SanitizeBotName(botName or AFN.Store.GetSelectedBot())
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
    local bot = Transport.SanitizeBotName(botName or AFN.Store.GetSelectedBot())
    if not bot then
        AFN.Store.AddNotification("warn", "brain", AFN.L("ERR_NO_BOT_SELECTED"))
        return false, "no_bot"
    end
    local lvl = tostring(level or "")
    return Transport.SendDotCommand(".af aimmo autonomy " .. bot .. " " .. lvl, "autonomy_set", bot, true)
end

function Transport.QuickAction(action, botName)
    local bot = Transport.SanitizeBotName(botName or AFN.Store.GetSelectedBot())
    if action == "regroup" then
        return Transport.SendDotCommand(".af order @all follow", "regroup", "@all", true)
    end
    if not bot then
        AFN.Store.AddNotification("warn", "command", AFN.L("ERR_NO_BOT_SELECTED"))
        return false, "no_bot"
    end
    if action == "stop" then
        return Transport.SendDotCommand(".af cancel " .. bot .. " all", "emergency_stop", bot, true)
    elseif action == "follow" or action == "stay" or action == "attack" or action == "status" then
        return Transport.SendDotCommand(".af bot " .. bot .. " " .. action, "quick_" .. action, bot, action ~= "status")
    end
    return false, "unsupported_quick_action"
end

function Transport.OnSystemMessage(msg)
    if type(msg) ~= "string" or msg == "" then
        return
    end
    if AFN.Compat.StartsWith(msg, "[AF1] ") then
        local complete, tag, botGuid, botName, body = AFN.Protocol.FeedAf1Line(msg)
        if complete then
            if tag == "FRIEND_AIMMO" then
                AFN.Protocol.ApplyAimmoPayload(botName, body)
            elseif tag == "FRIEND_ERROR" then
                AFN.Store.AddNotification("error", "server", AFN.Compat.EscapeSingleLine(body, 200))
                AFN.Store.RecordAction("server_error", botName or "", body, "error", "server")
            elseif tag == "FRIEND_THOUGHT" then
                AFN.Store.AddDialogue(botName or "Companion", "thought", body, "event", botName)
            elseif tag == "FRIEND_GEAR" or tag == "FRIEND_BAGS" or tag == "FRIEND_CRAFT" or tag == "FRIEND_CHOICES" then
                AFN.Store.server.inspections = AFN.Store.server.inspections or {}
                AFN.Store.server.inspections[tag] = {
                    bot = botName or "",
                    body = AFN.Compat.EscapeSingleLine(body, 600),
                    ts = AFN.Compat.TimestampStr(),
                }
                AFN.Store.MarkDirty("character")
            elseif tag == "FRIEND_ORDER_RESULT" then
                AFN.Store.RecordAction("order_result", botName or "", body, "confirmed", "server")
                AFN.Store.AddNotification("info", "order", AFN.Compat.EscapeSingleLine(body, 180))
            else
                AFN.Events.Emit("TELEMETRY_" .. tostring(tag), botGuid, botName, body)
            end
        end
    end
end

function Transport.OnAddonMessage(prefix, msg, channel, sender)
    AFN.Protocol.HandleAddonMessage(prefix, msg, channel, sender)
end

function Transport.Enable()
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
