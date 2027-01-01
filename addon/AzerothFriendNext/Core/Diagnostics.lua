-- AzerothFriendNext: Diagnostics.lua
-- Bounded diagnostics buffer, event counters, redaction, and measured metrics.

local Diagnostics = {
    MAX_ERRORS = 100,
    errors = {},
    eventCounts = {},
    reconnectCount = 0,
    droppedMessages = 0,
    lastLatencyMs = nil,
    lastRequestAt = nil,
    lastResponseAt = nil,
    developerMode = false,
}

AFN.Diagnostics = Diagnostics

local function PushBounded(list, item, maxLen)
    table.insert(list, item)
    while table.getn(list) > maxLen do
        table.remove(list, 1)
    end
end

function Diagnostics.Redact(text)
    if type(text) ~= "string" then
        return tostring(text or "")
    end
    local s = text
    s = string.gsub(s, "sk%-[A-Za-z0-9_%-]+", "<REDACTED_KEY>")
    s = string.gsub(s, "Bearer%s+[A-Za-z0-9%._%-]+", "Bearer <REDACTED>")
    s = string.gsub(s, "([Aa]pi[Kk]ey%s*[:=]%s*)[^%s|,;]+", "%1<REDACTED>")
    s = string.gsub(s, "([Tt]oken%s*[:=]%s*)[^%s|,;]+", "%1<REDACTED>")
    s = string.gsub(s, "([Pp]assword%s*[:=]%s*)[^%s|,;]+", "%1<REDACTED>")
    return s
end

function Diagnostics.RecordError(source, message)
    PushBounded(Diagnostics.errors, {
        ts = AFN.Compat.TimestampStr(),
        source = tostring(source or "unknown"),
        message = Diagnostics.Redact(AFN.Compat.EscapeSingleLine(message, 220)),
    }, Diagnostics.MAX_ERRORS)
end

function Diagnostics.CountEvent(eventName)
    local k = tostring(eventName or "unknown")
    Diagnostics.eventCounts[k] = (Diagnostics.eventCounts[k] or 0) + 1
end

function Diagnostics.MarkRequestSent()
    Diagnostics.lastRequestAt = AFN.Compat.Now()
end

function Diagnostics.MarkResponseReceived()
    local now = AFN.Compat.Now()
    Diagnostics.lastResponseAt = now
    if Diagnostics.lastRequestAt and now >= Diagnostics.lastRequestAt then
        Diagnostics.lastLatencyMs = AFN.Compat.Round((now - Diagnostics.lastRequestAt) * 1000)
    end
end

function Diagnostics.GetMemoryKB()
    if type(GetAddOnMemoryUsage) == "function" then
        local ok, kb = pcall(GetAddOnMemoryUsage, AFN.NAME)
        if ok and type(kb) == "number" then
            return AFN.Compat.Round(kb)
        end
    end
    if type(gcinfo) == "function" then
        local ok, kb = pcall(gcinfo)
        if ok and type(kb) == "number" then
            return AFN.Compat.Round(kb)
        end
    end
    return nil
end

function Diagnostics.GetTotalEvents()
    local total = 0
    local _, count
    for _, count in pairs(Diagnostics.eventCounts) do
        total = total + count
    end
    return total
end

function Diagnostics.ExportRedactedSummary()
    local info = AFN.Compat.GetClientInfo()
    local mem = Diagnostics.GetMemoryKB()
    local lines = {
        "AzerothFriendNext Diagnostics (Redacted)",
        "Version: " .. AFN.VERSION .. " | Client: " .. info.version .. " (build " .. info.build .. ", TOC " .. info.toc .. ")",
        "Connection: " .. tostring(AFN.STATE.connection),
        "MemoryKB: " .. (mem and tostring(mem) or "unavailable"),
        "TotalEvents: " .. tostring(Diagnostics.GetTotalEvents()),
        "DroppedMessages: " .. tostring(Diagnostics.droppedMessages),
        "Reconnects: " .. tostring(Diagnostics.reconnectCount),
        "LastLatencyMs: " .. (Diagnostics.lastLatencyMs and tostring(Diagnostics.lastLatencyMs) or "unavailable"),
        "SchedulerQueue: " .. tostring(AFN.Scheduler and AFN.Scheduler.QueueCount() or 0),
        "ErrorsRecorded: " .. tostring(table.getn(Diagnostics.errors)),
    }
    return table.concat(lines, "\n")
end

function Diagnostics.ClearErrors()
    Diagnostics.errors = {}
end

-- Safe, non-mutating local self-test (zero chat/server traffic).
function Diagnostics.RunSelfTest()
    local failed = 0
    local checks = 0
    local function Check(cond)
        checks = checks + 1
        if not cond then
            failed = failed + 1
        end
    end
    Check(type(AFN.Compat) == "table")
    Check(type(AFN.Store) == "table")
    Check(type(AFN.Protocol) == "table")
    Check(type(AFN.Transport) == "table")
    Check(type(AFN.Persistence) == "table")
    Check(AFN.Transport.SanitizeBotName("Friendbot") == "Friendbot")
    Check(AFN.Transport.SanitizeBotName("Bad Name") == nil)
    Check(AFN.Transport.SanitizeBotName("@all", true) == "@all")
    Check(AFN.Transport.SanitizeBotName("@all", false) == nil)
    local st1 = AFN.Transport.ParseOrderResultStage("accepted move ok")
    local st2 = AFN.Transport.ParseOrderResultStage("failed move blocked")
    Check(st1 == "confirmed")
    Check(st2 == "failed")
    local okPb = AFN.Playbook.ValidateStep(".af debug clear")
    Check(okPb == false)
    local summary = tostring(checks - failed) .. "/" .. tostring(checks) .. " local checks OK"
    return failed == 0, summary
end
