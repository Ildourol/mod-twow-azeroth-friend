-- AzerothFriendNext: Localization.lua
-- Translation lookup helper with safe fallback.

local Localization = {
    _locales = {},
    _active = "enUS",
}

AFN.Localization = Localization

function Localization.RegisterLocale(code, strings)
    if type(code) ~= "string" or type(strings) ~= "table" then
        return
    end
    if not Localization._locales[code] then
        Localization._locales[code] = {}
    end
    local k, v
    for k, v in pairs(strings) do
        Localization._locales[code][k] = v
    end
end

function Localization.SetLocale(code)
    if type(code) == "string" and Localization._locales[code] then
        Localization._active = code
        return true
    end
    return false
end

function Localization.Get(key, fallback)
    local active = Localization._locales[Localization._active]
    if active and active[key] ~= nil then
        return active[key]
    end
    local en = Localization._locales["enUS"]
    if en and en[key] ~= nil then
        return en[key]
    end
    return fallback or key
end

function AFN.L(key, fallback)
    return Localization.Get(key, fallback)
end
