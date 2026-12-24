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
        local self = this or s
        local p1 = (arg1 ~= nil) and arg1 or a1
        local p2 = (arg2 ~= nil) and arg2 or a2
        local p3 = (arg3 ~= nil) and arg3 or a3
        local p4 = (arg4 ~= nil) and arg4 or a4
        if prev then
            prev(self, p1, p2, p3, p4)
        end
        fn(self, p1, p2, p3, p4)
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

-- Native 1.12 bounded mouse-wheel scroll helper (uses getglobal, no _G).
function AF_ScrollFrameByWheel(scrollFrame, delta, stepPx)
    if not scrollFrame or not delta or delta == 0 then
        return
    end
    if scrollFrame.IsShown and not scrollFrame:IsShown() then
        return
    end

    local name = scrollFrame.GetName and scrollFrame:GetName()
    local scrollBar = (name and name ~= "") and getglobal(name .. "ScrollBar") or scrollFrame.scrollBar
    local minVal, maxVal = 0, 0
    if scrollBar and scrollBar.GetMinMaxValues then
        minVal, maxVal = scrollBar:GetMinMaxValues()
        minVal = tonumber(minVal) or 0
        maxVal = tonumber(maxVal) or 0
    elseif scrollFrame.GetVerticalScrollRange then
        maxVal = tonumber(scrollFrame:GetVerticalScrollRange()) or 0
    end
    if maxVal < minVal then
        maxVal = minVal
    end

    local step = (stepPx and stepPx > 0) and stepPx or nil
    if not step then
        local barH = (scrollBar and scrollBar.GetHeight and scrollBar:GetHeight())
            or (scrollFrame.GetHeight and scrollFrame:GetHeight())
            or 120
        step = math.max(24, math.floor(barH / 3))
    end

    local current = (scrollBar and scrollBar.GetValue and scrollBar:GetValue())
        or (scrollFrame.GetVerticalScroll and scrollFrame:GetVerticalScroll())
        or 0
    local nextVal = current - (delta * step)
    if nextVal < minVal then
        nextVal = minVal
    elseif nextVal > maxVal then
        nextVal = maxVal
    end

    if scrollBar and scrollBar.SetValue then
        scrollBar:SetValue(nextVal)
    elseif scrollFrame.SetVerticalScroll then
        scrollFrame:SetVerticalScroll(nextVal)
    end
end

-- Bind mouse-wheel scrolling onto a ScrollFrame, its ScrollBar, and optional overlay targets (e.g. row buttons).
function AF_EnableMouseWheelScroll(scrollFrame, stepPx, extraTargets)
    if not scrollFrame then
        return
    end
    if not scrollFrame.__afWheelBound then
        scrollFrame.__afWheelBound = true
        if scrollFrame.EnableMouseWheel then
            scrollFrame:EnableMouseWheel(true)
        end
        if scrollFrame.SetScript then
            scrollFrame:SetScript("OnMouseWheel", function()
                AF_ScrollFrameByWheel(this, arg1, stepPx)
            end)
        end
    end

    local name = scrollFrame.GetName and scrollFrame:GetName()
    local scrollBar = (name and name ~= "") and getglobal(name .. "ScrollBar") or scrollFrame.scrollBar
    if scrollBar and not scrollBar.__afWheelBound then
        scrollBar.__afWheelBound = true
        if scrollBar.EnableMouseWheel then
            scrollBar:EnableMouseWheel(true)
        end
        if scrollBar.SetScript then
            scrollBar:SetScript("OnMouseWheel", function()
                AF_ScrollFrameByWheel(scrollFrame, arg1, stepPx)
            end)
        end
    end

    if type(extraTargets) == "table" then
        for i = 1, table.getn(extraTargets) do
            local target = extraTargets[i]
            if target and not target.__afWheelBound then
                target.__afWheelBound = true
                if target.EnableMouseWheel then
                    target:EnableMouseWheel(true)
                end
                if target.SetScript then
                    target:SetScript("OnMouseWheel", function()
                        AF_ScrollFrameByWheel(scrollFrame, arg1, stepPx)
                    end)
                end
            end
        end
    end
end

-- Synchronize ScrollFrame child rect, bounded offset, and ScrollBar range/value.
function AF_SyncScrollFrame(scrollFrame, resetToTop)
    if not scrollFrame then
        return
    end
    if scrollFrame.UpdateScrollChildRect then
        scrollFrame:UpdateScrollChildRect()
    end
    local name = scrollFrame.GetName and scrollFrame:GetName()
    local scrollBar = (name and name ~= "") and getglobal(name .. "ScrollBar") or scrollFrame.scrollBar
    local maxRange = (scrollFrame.GetVerticalScrollRange and tonumber(scrollFrame:GetVerticalScrollRange())) or 0
    if maxRange < 0 then
        maxRange = 0
    end

    local target = 0
    if not resetToTop and scrollFrame.GetVerticalScroll then
        target = tonumber(scrollFrame:GetVerticalScroll()) or 0
        if target < 0 then
            target = 0
        elseif target > maxRange then
            target = maxRange
        end
    end

    if scrollBar and scrollBar.SetMinMaxValues then
        scrollBar:SetMinMaxValues(0, maxRange)
    end
    if scrollBar and scrollBar.SetValue then
        scrollBar:SetValue(target)
    end
    if scrollFrame.SetVerticalScroll then
        scrollFrame:SetVerticalScroll(target)
    end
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

if not string.gfind and string.gmatch then
    string.gfind = string.gmatch
end

local AF_Mod = math.mod or math.fmod

if not print then
    function print(msg)
        if DEFAULT_CHAT_FRAME then
            DEFAULT_CHAT_FRAME:AddMessage(tostring(msg))
        end
    end
end

local HEX_BYTES = {}
do
    local digits = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "A", "B", "C", "D", "E", "F" }
    for hi = 0, 15 do
        local h = digits[hi + 1]
        for lo = 0, 15 do
            local pair = h .. digits[lo + 1]
            local ch = string.char((hi * 16) + lo)
            HEX_BYTES[pair] = ch
            HEX_BYTES[string.lower(pair)] = ch
        end
    end
end

local JSON_ESCAPES = {
    n = "\n", r = "\r", t = "\t", b = "\b", f = "\f",
    ['"'] = '"', ["\\"] = "\\", ["/"] = "/",
}

local pending, completed = {}, {}
local lastPruneAt = 0

function AFDecodePacket(message)
    if type(message) ~= "string" then return nil end
    local id, index, count, hex = AF_Match(message, "^%[AF1%] (%d+):(%d+):(%d+):(%x+)$")
    index = tonumber(index)
    count = tonumber(count)
    if not id or not index or not count or count > 512 or index < 1 or index > count then
        return nil
    end
    local hexLen = string.len(hex or "")
    if hexLen > 180 or AF_Mod(hexLen, 2) ~= 0 then
        return nil
    end
    local now = GetTime()
    if (now - lastPruneAt) >= 3 or now < lastPruneAt then
        lastPruneAt = now
        for key, value in pairs(pending) do
            if (now - value.time) > 10 or now < value.time then pending[key] = nil end
        end
        for key, value in pairs(completed) do
            if (now - value) > 10 or now < value then completed[key] = nil end
        end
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
    local decoded = string.gsub(joined, "(%x%x)", function(h)
        return HEX_BYTES[h] or ""
    end)
    return decoded
end

-- Decode the server's JSON string fields, including escaped quotes and delimiters.
function AFDecodeObject(text)
    if type(text) ~= "string" then return nil end
    local result, i = {}, 1
    local textLen = string.len(text)
    local function skip()
        local nxt = string.find(text, "%S", i)
        if nxt then
            i = nxt
        else
            i = textLen + 1
        end
    end
    local function quoted()
        if string.sub(text, i, i) ~= '"' then error("Expected string") end
        i = i + 1
        local out = {}
        while i <= textLen do
            local special = string.find(text, '["\\]', i)
            if not special then
                error("Unterminated string")
            end
            if special > i then
                table.insert(out, string.sub(text, i, special - 1))
            end
            local c = string.sub(text, special, special)
            i = special + 1
            if c == '"' then
                return table.concat(out)
            end
            c = string.sub(text, i, i)
            i = i + 1
            if c == "u" then
                local hex4 = string.sub(text, i, i + 3)
                if string.len(hex4) ~= 4 or not string.find(hex4, "^%x%x%x%x$") then
                    error("Invalid unicode escape")
                end
                local cp = tonumber(hex4, 16)
                i = i + 4
                if cp >= 55296 and cp <= 56319 and string.sub(text, i, i + 1) == "\\u" then
                    local hexLow = string.sub(text, i + 2, i + 5)
                    if string.len(hexLow) == 4 and string.find(hexLow, "^%x%x%x%x$") then
                        local low = tonumber(hexLow, 16)
                        if low >= 56320 and low <= 57343 then
                            cp = 65536 + ((cp - 55296) * 1024) + (low - 56320)
                            i = i + 6
                        end
                    end
                end
                if cp < 128 then
                    c = string.char(cp)
                elseif cp < 2048 then
                    c = string.char(
                        192 + math.floor(cp / 64),
                        128 + AF_Mod(cp, 64)
                    )
                elseif cp < 65536 then
                    c = string.char(
                        224 + math.floor(cp / 4096),
                        128 + AF_Mod(math.floor(cp / 64), 64),
                        128 + AF_Mod(cp, 64)
                    )
                elseif cp <= 1114111 then
                    c = string.char(
                        240 + math.floor(cp / 262144),
                        128 + AF_Mod(math.floor(cp / 4096), 64),
                        128 + AF_Mod(math.floor(cp / 64), 64),
                        128 + AF_Mod(cp, 64)
                    )
                else
                    c = "?"
                end
                table.insert(out, c)
            else
                local esc = JSON_ESCAPES[c]
                if not esc then error("Unsupported escape") end
                table.insert(out, esc)
            end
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
            elseif string.find(ch, "^[%d%-]") then
                local numStart, numEnd = string.find(text, "^[%d%.%-]+", i)
                local numStr = numStart and string.sub(text, numStart, numEnd) or ""
                result[key] = tonumber(numStr) or 0
                i = i + string.len(numStr)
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
