-- AzerothFriendNext: Compat.lua
-- Strict Vanilla 1.12.1 / Turtle WoW 1.18.1 (Lua 5.0) compatibility adapter.
-- Never assumes modern Retail/Classic APIs (C_Timer, C_Map, C_ChatInfo, Mixin).

local Compat = {}
AFN.Compat = Compat

function Compat.GetLen(t)
    if type(t) ~= "table" then
        return 0
    end
    return table.getn(t)
end

function Compat.Mod(a, b)
    return math.mod(a, b)
end

function Compat.Now()
    if type(GetTime) == "function" then
        return GetTime()
    end
    return 0
end

function Compat.TimestampStr()
    if type(date) == "function" then
        return date("%H:%M:%S")
    end
    return "00:00:00"
end

function Compat.DateStr()
    if type(date) == "function" then
        return date("%Y-%m-%d %H:%M:%S")
    end
    return ""
end

function Compat.Trim(s)
    if type(s) ~= "string" then
        return ""
    end
    local _, _, trimmed = string.find(s, "^%s*(.-)%s*$")
    return trimmed or ""
end

function Compat.Lower(s)
    if type(s) ~= "string" then
        return ""
    end
    return string.lower(s)
end

function Compat.Split(str, sep)
    local result = {}
    if type(str) ~= "string" or str == "" then
        return result
    end
    if type(sep) ~= "string" or sep == "" then
        table.insert(result, str)
        return result
    end
    local start = 1
    local sepLen = string.len(sep)
    while true do
        local pos = string.find(str, sep, start, true)
        if not pos then
            table.insert(result, string.sub(str, start))
            break
        end
        table.insert(result, string.sub(str, start, pos - 1))
        start = pos + sepLen
    end
    return result
end

function Compat.SplitLines(text)
    local out = {}
    if type(text) ~= "string" or text == "" then
        return out
    end
    local norm = string.gsub(text, "\r\n", "\n")
    norm = string.gsub(norm, "\r", "\n")
    return Compat.Split(norm, "\n")
end

function Compat.EscapeMarkup(text)
    if text == nil then
        return ""
    end
    local s = tostring(text)
    -- Prevent untrusted pipe escape injection in WoW chat/font strings.
    s = string.gsub(s, "|", "||")
    -- Strip ASCII control chars except newline and tab.
    s = string.gsub(s, "[%z\1-\8\11-\12\14-\31]", "")
    return s
end

function Compat.EscapeSingleLine(text, maxLen)
    local s = Compat.EscapeMarkup(text)
    s = string.gsub(s, "\r", " ")
    s = string.gsub(s, "\n", " ")
    if maxLen and maxLen > 0 and string.len(s) > maxLen then
        s = string.sub(s, 1, maxLen)
    end
    return s
end

function Compat.Clamp(val, lo, hi)
    local n = tonumber(val) or lo
    if n < lo then
        return lo
    end
    if n > hi then
        return hi
    end
    return n
end

function Compat.Round(val)
    local n = tonumber(val) or 0
    if n >= 0 then
        return math.floor(n + 0.5)
    end
    return math.ceil(n - 0.5)
end

function Compat.ShallowCopy(src)
    local dst = {}
    if type(src) ~= "table" then
        return dst
    end
    local k, v
    for k, v in pairs(src) do
        dst[k] = v
    end
    return dst
end

function Compat.DeepCopy(src, depth)
    local d = depth or 0
    if d > 8 or type(src) ~= "table" then
        return src
    end
    local dst = {}
    local k, v
    for k, v in pairs(src) do
        dst[k] = Compat.DeepCopy(v, d + 1)
    end
    return dst
end

function Compat.StartsWith(str, prefix)
    if type(str) ~= "string" or type(prefix) ~= "string" then
        return false
    end
    local plen = string.len(prefix)
    if plen == 0 then
        return true
    end
    return string.sub(str, 1, plen) == prefix
end

function Compat.ContainsCI(haystack, needle)
    if type(needle) ~= "string" or needle == "" then
        return true
    end
    if type(haystack) ~= "string" or haystack == "" then
        return false
    end
    return string.find(string.lower(haystack), string.lower(needle), 1, true) ~= nil
end

function Compat.GetClientInfo()
    local version, build, buildDate, toc = "unknown", "unknown", "unknown", "11200"
    if type(GetBuildInfo) == "function" then
        local v, b, d, t = GetBuildInfo()
        version = tostring(v or "unknown")
        build = tostring(b or "unknown")
        buildDate = tostring(d or "unknown")
        toc = tostring(t or "11200")
    end
    return {
        version = version,
        build = build,
        buildDate = buildDate,
        toc = toc,
    }
end

function Compat.GetPlayerIdentity()
    local name = (type(UnitName) == "function" and UnitName("player")) or "Unknown"
    local realm = (type(GetRealmName) == "function" and GetRealmName()) or "Unknown"
    local _, classToken = "", "UNKNOWN"
    if type(UnitClass) == "function" then
        _, classToken = UnitClass("player")
        if type(classToken) ~= "string" then
            classToken = "UNKNOWN"
        end
    end
    local level = (type(UnitLevel) == "function" and UnitLevel("player")) or 1
    return {
        name = name,
        realm = realm,
        key = realm .. "::" .. name,
        classToken = classToken,
        level = level,
    }
end

function Compat.GetZoneInfo()
    local realZone = (type(GetRealZoneText) == "function" and GetRealZoneText()) or ""
    local subZone = (type(GetSubZoneText) == "function" and GetSubZoneText()) or ""
    local x, y = nil, nil
    if type(GetPlayerMapPosition) == "function" then
        local px, py = GetPlayerMapPosition("player")
        if px and py and (px > 0 or py > 0) then
            x = math.floor(px * 1000) / 10
            y = math.floor(py * 1000) / 10
        end
    end
    return {
        zone = realZone,
        subZone = subZone,
        x = x,
        y = y,
    }
end

function Compat.GetGroupInfo()
    local numRaid = (type(GetNumRaidMembers) == "function" and GetNumRaidMembers()) or 0
    local numParty = (type(GetNumPartyMembers) == "function" and GetNumPartyMembers()) or 0
    local inRaid = numRaid > 0
    local inParty = (numParty > 0) and (not inRaid)
    local count = inRaid and numRaid or (inParty and (numParty + 1) or 1)
    return {
        inRaid = inRaid,
        inParty = inParty,
        numRaid = numRaid,
        numParty = numParty,
        size = count,
    }
end

function Compat.GetApiManifest()
    return {
        CreateFrame = type(CreateFrame) == "function",
        SendChatMessage = type(SendChatMessage) == "function",
        SendAddonMessage = type(SendAddonMessage) == "function",
        GetBuildInfo = type(GetBuildInfo) == "function",
        GetTime = type(GetTime) == "function",
        GetAddOnInfo = type(GetAddOnInfo) == "function",
        IsAddOnLoaded = type(IsAddOnLoaded) == "function",
        GetPlayerMapPosition = type(GetPlayerMapPosition) == "function",
        GetContainerNumSlots = type(GetContainerNumSlots) == "function",
        GetInventoryItemLink = type(GetInventoryItemLink) == "function",
        GetNumQuestLogEntries = type(GetNumQuestLogEntries) == "function",
        GetAddOnMemoryUsage = type(GetAddOnMemoryUsage) == "function",
        UnitAffectingCombat = type(UnitAffectingCombat) == "function",
        UnitClass = type(UnitClass) == "function",
        UnitHealth = type(UnitHealth) == "function",
        UnitMana = type(UnitMana) == "function",
    }
end

function Compat.SendChat(text, chatType, language, target)
    if type(SendChatMessage) ~= "function" then
        return false, "api_unavailable"
    end
    local ok, err = pcall(SendChatMessage, tostring(text or ""), chatType or "SAY", language, target)
    if not ok then
        return false, tostring(err)
    end
    return true, nil
end

function Compat.SendAddon(prefix, payload, channel, target)
    if type(SendAddonMessage) ~= "function" then
        return false, "api_unavailable"
    end
    local ok, err = pcall(SendAddonMessage, tostring(prefix), tostring(payload), channel or "GUILD", target)
    if not ok then
        return false, tostring(err)
    end
    return true, nil
end

function Compat.IsInCombat()
    if type(UnitAffectingCombat) == "function" then
        return UnitAffectingCombat("player") and true or false
    end
    return false
end

function Compat.ClassColorHex(classToken)
    local colors = {
        WARRIOR = "ffc79c6e",
        PALADIN = "fff58cba",
        HUNTER  = "ffabd473",
        ROGUE   = "fffff569",
        PRIEST  = "ffffffff",
        SHAMAN  = "ff0070de",
        MAGE    = "ff69ccf0",
        WARLOCK = "ff9482c9",
        DRUID   = "ffff7d0a",
    }
    return colors[string.upper(tostring(classToken or ""))] or "ffdddddd"
end

function Compat.ColorText(text, hexArgb)
    return "|c" .. (hexArgb or "ffffffff") .. tostring(text or "") .. "|r"
end

function Compat.RegisterSlash(name, aliases, handler)
    local upper = string.upper(name)
    SlashCmdList[upper] = handler
    local i
    for i = 1, Compat.GetLen(aliases) do
        setglobal("SLASH_" .. upper .. tostring(i), aliases[i])
    end
end
