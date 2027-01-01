-- AzerothFriendNext: Integrations.lua
-- Opt-in detection of optional Vanilla/Turtle WoW addons. Zero hard dependencies.

local Integrations = {
    _detected = {},
    _scanned = false,
}

AFN.Integrations = Integrations

local function IsLoaded(name)
    if type(IsAddOnLoaded) == "function" then
        local ok, loaded = pcall(IsAddOnLoaded, name)
        return ok and (loaded and true or false)
    end
    return false
end

function Integrations.Scan()
    Integrations._detected = {
        pfUI = { loaded = IsLoaded("pfUI"), desc = "Optional skin/layout coexistence" },
        pfQuest = { loaded = IsLoaded("pfQuest"), desc = "Optional quest database coexistence" },
        pfQuestTurtle = { loaded = IsLoaded("pfQuest-turtle"), desc = "Optional Turtle WoW quest data coexistence" },
        TortoiseBotsManager = { loaded = IsLoaded("TortoiseBotsManager"), desc = "Optional TortoiseBots UI coexistence" },
    }
    Integrations._scanned = true
    return Integrations._detected
end

function Integrations.GetStatus()
    if not Integrations._scanned then
        Integrations.Scan()
    end
    return Integrations._detected
end

function Integrations.IsAvailable(key)
    local st = Integrations.GetStatus()
    return st[key] and st[key].loaded == true or false
end

AFN.RegisterModule("Integrations", {
    Enable = function()
        Integrations.Scan()
    end,
})
