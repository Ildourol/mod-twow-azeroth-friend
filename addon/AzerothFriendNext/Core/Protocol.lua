-- AzerothFriendNext: Protocol.lua
-- Strict clean-sheet parser for verified existing server wire formats:
--   1. [AF1] <serial>:<part>:<total>:<hex180> chunked SysMessage envelope
--      -> inner [AFBOT <guid> <name>] [<TAG>] <payload>
--   2. Pipe-delimited key=value lines inside FRIEND_AIMMO
--   3. Tab-delimited AFUI / OAPM addon messages
-- Zero mutation replay, bounded buffers, rejects malformed/oversized frames.

local Protocol = {
    MAX_PARTS = 512,
    MAX_SERIAL_BUFFERS = 16,
    MAX_HEX_LEN = 4096,
    REASSEMBLY_TTL_SEC = 30,
    _reassembly = {},
    _reassemblyOrder = {},
    _listBuffer = nil,
    _listSeen = nil,
    _listExpectedCount = nil,
}

local CLASS_ID_MAP = {
    ["1"] = "WARRIOR",
    ["2"] = "PALADIN",
    ["3"] = "HUNTER",
    ["4"] = "ROGUE",
    ["5"] = "PRIEST",
    ["7"] = "SHAMAN",
    ["8"] = "MAGE",
    ["9"] = "WARLOCK",
    ["11"] = "DRUID",
}

local function NormalizeClassToken(raw)
    local s = AFN.Compat.Trim(tostring(raw or ""))
    if CLASS_ID_MAP[s] then
        return CLASS_ID_MAP[s]
    end
    local up = string.upper(s)
    if up ~= "" then
        return up
    end
    return "UNKNOWN"
end

AFN.Protocol = Protocol

local function HexToBytes(hex)
    if type(hex) ~= "string" then
        return nil
    end
    local len = string.len(hex)
    if len == 0 or math.mod(len, 2) ~= 0 or len > Protocol.MAX_HEX_LEN then
        return nil
    end
    local out = {}
    local i
    for i = 1, len, 2 do
        local byteStr = string.sub(hex, i, i + 1)
        local n = tonumber(byteStr, 16)
        if not n then
            return nil
        end
        table.insert(out, string.char(n))
    end
    return table.concat(out)
end

local function PruneStaleReassembly()
    local now = AFN.Compat.Now()
    if now <= 0 then
        return
    end
    local i
    for i = table.getn(Protocol._reassemblyOrder), 1, -1 do
        local ser = Protocol._reassemblyOrder[i]
        local buf = Protocol._reassembly[ser]
        if buf and buf.createdAt > 0 and (now - buf.createdAt) > Protocol.REASSEMBLY_TTL_SEC then
            Protocol._reassembly[ser] = nil
            table.remove(Protocol._reassemblyOrder, i)
            if AFN.Diagnostics then
                AFN.Diagnostics.droppedMessages = AFN.Diagnostics.droppedMessages + 1
            end
        end
    end
end

local function EvictOldBuffers()
    PruneStaleReassembly()
    while table.getn(Protocol._reassemblyOrder) > Protocol.MAX_SERIAL_BUFFERS do
        local oldSerial = table.remove(Protocol._reassemblyOrder, 1)
        Protocol._reassembly[oldSerial] = nil
        if AFN.Diagnostics then
            AFN.Diagnostics.droppedMessages = AFN.Diagnostics.droppedMessages + 1
        end
    end
end

function Protocol.HexDecode(hex)
    return HexToBytes(hex)
end

-- Parses "[AF1] <serial>:<part>:<total>:<hex>"
-- Returns complete, tag, botGuid, botName, body
function Protocol.FeedAf1Line(line)
    if type(line) ~= "string" or not AFN.Compat.StartsWith(line, "[AF1] ") then
        return false, nil, nil, nil, nil
    end
    local _, _, serialStr, partStr, totalStr, hexPayload =
        string.find(line, "^%[AF1%]%s+(%d+):(%d+):(%d+):([0-9a-fA-F]+)%s*$")
    if not serialStr then
        if AFN.Diagnostics then
            AFN.Diagnostics.droppedMessages = AFN.Diagnostics.droppedMessages + 1
        end
        return false, nil, nil, nil, nil
    end
    local part = tonumber(partStr)
    local total = tonumber(totalStr)
    if not part or not total or total < 1 or total > Protocol.MAX_PARTS or part < 1 or part > total then
        if AFN.Diagnostics then
            AFN.Diagnostics.droppedMessages = AFN.Diagnostics.droppedMessages + 1
        end
        return false, nil, nil, nil, nil
    end
    local decoded = HexToBytes(hexPayload)
    if not decoded then
        if AFN.Diagnostics then
            AFN.Diagnostics.droppedMessages = AFN.Diagnostics.droppedMessages + 1
        end
        return false, nil, nil, nil, nil
    end

    local buf = Protocol._reassembly[serialStr]
    if not buf then
        buf = { total = total, parts = {}, received = 0, createdAt = AFN.Compat.Now() }
        Protocol._reassembly[serialStr] = buf
        table.insert(Protocol._reassemblyOrder, serialStr)
        EvictOldBuffers()
    end
    if buf.total ~= total then
        if AFN.Diagnostics then
            AFN.Diagnostics.droppedMessages = AFN.Diagnostics.droppedMessages + 1
        end
        return false, nil, nil, nil, nil
    end
    if not buf.parts[part] then
        buf.parts[part] = decoded
        buf.received = buf.received + 1
    end
    if buf.received < buf.total then
        return false, nil, nil, nil, nil
    end

    local chunks = {}
    local i
    for i = 1, buf.total do
        table.insert(chunks, buf.parts[i] or "")
    end
    Protocol._reassembly[serialStr] = nil
    for i = table.getn(Protocol._reassemblyOrder), 1, -1 do
        if Protocol._reassemblyOrder[i] == serialStr then
            table.remove(Protocol._reassemblyOrder, i)
        end
    end

    local full = table.concat(chunks)
    return Protocol.UnwrapAfBot(full)
end

-- Unwraps "[AFBOT <guid> <name>] [<TAG>] <payload>" or "[FRIEND_ERROR] <payload>"
function Protocol.UnwrapAfBot(full)
    if type(full) ~= "string" then
        return false, nil, nil, nil, nil
    end
    local _, _, guid, name, tag, body = string.find(full, "^%[AFBOT%s+(%d+)%s+([^%]]+)%]%s+%[([A-Z0-9_]+)%]%s*(.*)$")
    if tag then
        return true, tag, tonumber(guid), AFN.Compat.Trim(name), body or ""
    end
    local _, _, errTag, errBody = string.find(full, "^%[(FRIEND_[A-Z0-9_]+)%]%s*(.*)$")
    if errTag then
        return true, errTag, nil, nil, errBody or ""
    end
    return false, nil, nil, nil, nil
end

-- Parses "TAG|key1=val1|key2=val2|..." (safely ignores bare prose lines like "Upgrades:")
function Protocol.ParsePipeLine(line)
    if type(line) ~= "string" or line == "" then
        return nil, {}
    end
    if not string.find(line, "|", 1, true) then
        return nil, {}
    end
    local parts = AFN.Compat.Split(line, "|")
    local tag = AFN.Compat.Trim(parts[1] or "")
    local fields = {}
    local i
    for i = 2, table.getn(parts) do
        local seg = parts[i]
        local eq = string.find(seg, "=", 1, true)
        if eq then
            local k = AFN.Compat.Trim(string.sub(seg, 1, eq - 1))
            local v = string.sub(seg, eq + 1)
            if k ~= "" then
                fields[k] = v
            end
        end
    end
    return tag, fields
end

-- Applies a FRIEND_AIMMO body directly into AFN.Store.server.
function Protocol.ApplyAimmoPayload(botName, body)
    local lines = AFN.Compat.SplitLines(body)
    local srv = AFN.Store.server
    local sawAmb, sawRel, sawLearn, sawDiary, sawLog, sawGate, sawReceipt = false, false, false, false, false, false, false
    local newAmb, newRel, newLearn, newDiary, newLog, newGate, newReceipts = {}, {}, {}, {}, {}, {}, {}
    local i

    for i = 1, table.getn(lines) do
        local line = AFN.Compat.Trim(lines[i])
        if line ~= "" then
            local tag, f = Protocol.ParsePipeLine(line)
            if tag == "BRAIN" then
                local rawBot = AFN.Compat.Trim(tostring(f.bot or ""))
                local displayBot = (rawBot ~= "" and not string.find(rawBot, "^%d+$")) and rawBot or (botName or rawBot)
                srv.brain = {
                    bot = displayBot,
                    autonomy = f.autonomy or "unknown",
                    mood = f.mood or "neutral",
                    conf = f.conf or "0",
                    intention = f.intention or "none",
                    activity = f.activity or "idle",
                    reason = f.reason or "none",
                    updatedAt = AFN.Compat.Now(),
                }
                if botName and botName ~= "" then
                    AFN.Store.UpsertBot(botName, {
                        autonomy = srv.brain.autonomy,
                        mood = srv.brain.mood,
                        activity = srv.brain.activity,
                        owned = true,
                    })
                end
            elseif tag == "PERS" then
                srv.personality = f
            elseif tag == "NEEDS" then
                srv.needs = f
            elseif tag == "AMB" then
                sawAmb = true
                table.insert(newAmb, f)
            elseif tag == "REL" then
                sawRel = true
                table.insert(newRel, f)
            elseif tag == "LEARN" then
                sawLearn = true
                table.insert(newLearn, f)
            elseif tag == "DRIVES" then
                srv.drives = f
            elseif tag == "BUDGET" then
                srv.budget = f
            elseif tag == "CFG" then
                srv.options = f
            elseif tag == "FLAGS" then
                srv.flags = f
            elseif tag == "MODE" then
                srv.modes = f
            elseif tag == "MIND" then
                srv.mind = f
            elseif tag == "WORLD" then
                srv.world = f
            elseif tag == "PROVENANCE" then
                srv.provenance = f
            elseif tag == "ROLLUP" then
                srv.rollup = f
            elseif tag == "EWMA" then
                srv.ewma = f
            elseif tag == "DIARY" then
                sawDiary = true
                table.insert(newDiary, f)
            elseif tag == "LOG" then
                sawLog = true
                table.insert(newLog, f)
            elseif tag == "GATES" then
                sawGate = true
                table.insert(newGate, f)
            elseif tag == "RECEIPT" then
                sawReceipt = true
                table.insert(newReceipts, f)
            end
        end
    end

    if sawAmb then srv.ambitions = newAmb end
    if sawRel then srv.relationships = newRel end
    if sawLearn then srv.learning = newLearn end
    if sawDiary then srv.diary = newDiary end
    if sawLog then srv.logs = newLog end
    if sawGate then srv.gates = newGate end
    if sawReceipt then srv.receipts = newReceipts end

    srv.lastSyncAt = AFN.Compat.Now()
    srv.lastSyncText = AFN.Compat.TimestampStr()
    AFN.Store.SetConnection("connected")
    if AFN.Diagnostics then
        AFN.Diagnostics.MarkResponseReceived()
    end
    AFN.Store.MarkDirty("aimmo")
end

-- Parses tab-delimited AFUI/OAPM addon message payloads.
function Protocol.HandleAddonMessage(prefix, message)
    if prefix ~= "AFUI" and prefix ~= "OAPM" then
        return false
    end
    if type(message) ~= "string" or message == "" then
        return false
    end
    local parts = AFN.Compat.Split(message, "\t")
    local recType = parts[1] or ""
    if recType == "H" then
        local active = (parts[2] == "1") and (string.lower(tostring(parts[3] or "")) ~= "inactive")
        AFN.Store.SetConnection(active and "connected" or "degraded")
        AFN.Store.server.lastSyncAt = AFN.Compat.Now()
        AFN.Store.server.lastSyncText = AFN.Compat.TimestampStr()
        if AFN.Diagnostics then
            AFN.Diagnostics.MarkResponseReceived()
        end
        return true
    elseif recType == "LB" then
        -- List begin: start buffering rows to validate against LZ count.
        Protocol._listBuffer = {}
        Protocol._listSeen = {}
        Protocol._listExpectedCount = nil
        return true
    elseif recType == "LZ" then
        if Protocol._listBuffer then
            local expectedCount = tonumber(parts[2])
            local gotCount = table.getn(Protocol._listBuffer)
            -- Reject truncated/mismatched snapshots (do NOT falsely offline bots).
            if expectedCount and expectedCount ~= gotCount then
                if AFN.Diagnostics then
                    AFN.Diagnostics.droppedMessages = AFN.Diagnostics.droppedMessages + 1
                end
                AFN.Store.AddNotification("warn", "roster", "Incomplete roster snapshot discarded.")
                Protocol._listBuffer = nil
                Protocol._listSeen = nil
                return true
            end
            local seen = {}
            local i
            for i = 1, gotCount do
                seen[Protocol._listBuffer[i]] = true
            end
            local name, rec
            for name, rec in pairs(AFN.Store.server.bots) do
                if not seen[name] and rec.owned then
                    rec.online = false
                    rec.state = "offline"
                end
            end
            Protocol._listBuffer = nil
            Protocol._listSeen = nil
            Protocol._listExpectedCount = nil
            AFN.Store.MarkDirty("roster")
        end
        return true
    elseif recType == "L" then
        -- L\t<guid>\t<name>\t<lvl>\t<classId>\t<zone>\t<tier>\t<state>\t<doing>
        local name = parts[3] or ""
        if name ~= "" then
            local stateStr = string.lower(tostring(parts[8] or ""))
            local isOnline = (stateStr == "idle" or stateStr == "fighting" or stateStr == "dead" or
                              stateStr == "online" or stateStr == "1" or stateStr == "active")
            AFN.Store.UpsertBot(name, {
                guid = tonumber(parts[2]),
                level = tonumber(parts[4]),
                class = NormalizeClassToken(parts[5]),
                zone = parts[6] or "",
                tier = parts[7] or "",
                state = stateStr ~= "" and stateStr or "unknown",
                online = isOnline,
                activity = parts[9] or "idle",
                owned = true,
            })
            if Protocol._listBuffer then
                if not Protocol._listSeen then
                    Protocol._listSeen = {}
                end
                if not Protocol._listSeen[name] then
                    Protocol._listSeen[name] = true
                    table.insert(Protocol._listBuffer, name)
                end
            end
        end
        return true
    elseif recType == "M" then
        local msg = parts[2] or ""
        AFN.Store.AddNotification("info", "server", msg)
        AFN.Store.RecordAction("server_msg", "", msg, "received", "server")
        return true
    elseif recType == "B" or recType == "P" or recType == "Z" then
        AFN.Store.MarkDirty("aimmo")
        return true
    elseif recType == "G" then
        local name = parts[2] or ""
        if name ~= "" and AFN.Store.server.bots[name] then
            AFN.Store.server.bots[name].online = false
            AFN.Store.server.bots[name].state = "offline"
            AFN.Store.MarkDirty("roster")
        end
        return true
    elseif recType == "W" then
        local msg = table.concat(parts, " ", 2)
        if msg ~= "" then
            AFN.Store.RecordAction("watch", "", msg, "observed", "server")
        end
        return true
    end
    return false
end

function Protocol.ResetBuffers()
    Protocol._reassembly = {}
    Protocol._reassemblyOrder = {}
    Protocol._listBuffer = nil
    Protocol._listSeen = nil
end
