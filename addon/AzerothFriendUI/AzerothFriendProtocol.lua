-- AzerothFriend protocol v1 & Lua 5.0 compatibility helpers (Turtle WoW 1.18.1 / Interface 11200).
-- Pure 7-bit ASCII without BOM.

function AF_Match(str, pattern)
    if type(str) ~= "string" or type(pattern) ~= "string" then
        return nil
    end
    local s, e, c1, c2, c3, c4, c5, c6 = string.find(str, pattern)
    if not s then
        return nil
    end
    if c1 ~= nil then
        return c1, c2, c3, c4, c5, c6
    end
    return string.sub(str, s, e)
end

function AF_CopyTable(src)
    if type(src) ~= "table" then
        return src
    end
    local copy = {}
    for k, v in pairs(src) do
        if type(v) == "table" then
            copy[k] = AF_CopyTable(v)
        else
            copy[k] = v
        end
    end
    return copy
end

function AF_HookScript(frame, handlerName, fn)
    if not frame or not handlerName or not fn then
        return
    end
    local prev = frame:GetScript(handlerName)
    frame:SetScript(handlerName, function(s, a1, a2, a3, a4)
        if prev then
            prev(s, a1, a2, a3, a4)
        end
        fn(s, a1, a2, a3, a4)
    end)
end

function AF_SetSize(frame, w, h)
    if not frame then
        return
    end
    if w then frame:SetWidth(w) end
    if h then frame:SetHeight(h) end
end

function AF_HasFocus(editBox)
    if not editBox then
        return false
    end
    return editBox.__afFocused and true or false
end

function AF_TrackFocus(editBox)
    if not editBox then
        return
    end
    AF_HookScript(editBox, "OnEditFocusGained", function()
        this.__afFocused = true
    end)
    AF_HookScript(editBox, "OnEditFocusLost", function()
        this.__afFocused = false
    end)
end

function AF_EstimateTextHeight(text, widthPx, minHeight)
    local s = tostring(text or "")
    local w = (widthPx and widthPx > 80) and widthPx or 300
    local charsPerLine = math.max(24, math.floor(w / 6.5))
    local totalLines = 1
    local pos = 1
    local len = string.len(s)
    while pos <= len do
        local nl = string.find(s, "\n", pos, true)
        local segLen
        if nl then
            segLen = nl - pos
            pos = nl + 1
        else
            segLen = len - pos + 1
            pos = len + 1
        end
        local wrapped = math.max(1, math.ceil(math.max(1, segLen) / charsPerLine))
        totalLines = totalLines + wrapped
    end
    return math.max((totalLines * 13) + 24, minHeight or 120)
end

if not getglobal then
    local env = getfenv and getfenv(0) or _ENV
    function getglobal(name)
        return env and env[name] or nil
    end
end

if not setglobal then
    local env = getfenv and getfenv(0) or _ENV
    function setglobal(name, val)
        if env then env[name] = val end
    end
end

if not table.getn then
    table.getn = function(t)
        if type(t) ~= "table" then return 0 end
        local n = 0
        for i, _ in ipairs(t) do
            n = i
        end
        return n
    end
end

if not print then
    function print(msg)
        if DEFAULT_CHAT_FRAME then
            DEFAULT_CHAT_FRAME:AddMessage(tostring(msg))
        end
    end
end

local pending, completed = {}, {}

function AFDecodePacket(message)
    if type(message) ~= "string" then return nil end
    local id, index, count, hex = AF_Match(message, "^%[AF1%] (%d+):(%d+):(%d+):(%x+)$")
    index = tonumber(index)
    count = tonumber(count)
    if not id or not index or not count or count > 512 or index < 1 or index > count then
        return nil
    end
    local hexLen = string.len(hex or "")
    if hexLen > 180 or math.mod(hexLen, 2) ~= 0 then
        return nil
    end
    local now = GetTime()
    for key, value in pairs(pending) do
        if (now - value.time) > 10 or now < value.time then pending[key] = nil end
    end
    for key, value in pairs(completed) do
        if (now - value) > 10 or now < value then completed[key] = nil end
    end
    if completed[id] then return nil end
    local packet = pending[id] or { time = now, count = count, parts = {}, received = 0 }
    if packet.count ~= count then
        pending[id] = nil
        return nil
    end
    if not packet.parts[index] then
        packet.received = packet.received + 1
    end
    packet.parts[index] = hex
    pending[id] = packet
    if packet.received ~= count then return nil end
    pending[id] = nil
    completed[id] = now
    local joined = table.concat(packet.parts)
    local decoded = string.gsub(joined, "(%x%x)", function(pair)
        return string.char(tonumber(pair, 16))
    end)
    return decoded
end

-- Decode the server's JSON string fields, including escaped quotes and delimiters.
function AFDecodeObject(text)
    if type(text) ~= "string" then return nil end
    local result, i = {}, 1
    local textLen = string.len(text)
    local function skip()
        while i <= textLen and AF_Match(string.sub(text, i, i), "%s") do
            i = i + 1
        end
    end
    local function quoted()
        if string.sub(text, i, i) ~= '"' then error("Expected string") end
        i = i + 1
        local out = {}
        while i <= textLen do
            local c = string.sub(text, i, i)
            i = i + 1
            if c == '"' then
                return table.concat(out)
            end
            if c == "\\" then
                c = string.sub(text, i, i)
                i = i + 1
                local escapes = { n = "\n", r = "\r", t = "\t", b = "\b", f = "\f", ['"'] = '"', ["\\"] = "\\", ["/"] = "/" }
                if not escapes[c] then error("Unsupported escape") end
                c = escapes[c]
            end
            table.insert(out, c)
        end
        error("Unterminated string")
    end
    local ok = pcall(function()
        skip()
        if string.sub(text, i, i) ~= "{" then error("Expected object") end
        i = i + 1
        while true do
            skip()
            if string.sub(text, i, i) == "}" then return end
            local key = quoted()
            skip()
            if string.sub(text, i, i) ~= ":" then error("Expected colon") end
            i = i + 1
            skip()
            local ch = string.sub(text, i, i)
            if ch == '"' then
                result[key] = quoted()
            elseif string.sub(text, i, i + 3) == "true" then
                result[key] = true
                i = i + 4
            elseif string.sub(text, i, i + 4) == "false" then
                result[key] = false
                i = i + 5
            elseif string.sub(text, i, i + 3) == "null" then
                result[key] = nil
                i = i + 4
            elseif AF_Match(ch, "[%d%-]") then
                local numStr = AF_Match(string.sub(text, i), "^([%d%.%-]+)")
                result[key] = tonumber(numStr) or 0
                i = i + string.len(numStr or "")
            else
                error("Unexpected value")
            end
            skip()
            local sep = string.sub(text, i, i)
            i = i + 1
            if sep == "}" then return end
            if sep ~= "," then error("Expected comma") end
        end
    end)
    if ok then
        return result
    end
    return nil
end
