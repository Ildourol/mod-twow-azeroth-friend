-- AzerothFriendNext: Bootstrap.lua
-- Clean-sheet single global namespace and deterministic module lifecycle.
-- Strict Lua 5.0 / Vanilla 1.12.1 (Interface 11200) compatible.

AzerothFriendNext = {
    NAME = "AzerothFriendNext",
    TITLE = "Azeroth Friend Next",
    VERSION = "1.1.0",
    SCHEMA_VERSION = 2,
    INTERFACE = 11200,
    MODULES = {},
    MODULE_ORDER = {},
    STATE = {
        initialized = false,
        enabled = false,
        inWorld = false,
        connection = "disconnected",
    },
}

-- Short convenience alias (non-legacy, single global table).
AFN = AzerothFriendNext

function AFN.RegisterModule(name, mod)
    if type(name) ~= "string" or name == "" then
        return nil
    end
    if type(mod) ~= "table" then
        mod = {}
    end
    if not AFN.MODULES[name] then
        table.insert(AFN.MODULE_ORDER, name)
    end
    mod.name = name
    mod._initialized = false
    mod._enabled = false
    AFN.MODULES[name] = mod
    return mod
end

function AFN.GetModule(name)
    return AFN.MODULES[name]
end

function AFN.SafeCall(fn, a1, a2, a3, a4, a5, a6)
    if type(fn) ~= "function" then
        return false, "not_a_function"
    end
    local ok, err = pcall(fn, a1, a2, a3, a4, a5, a6)
    if not ok then
        if AFN.Diagnostics and AFN.Diagnostics.RecordError then
            AFN.Diagnostics.RecordError("safecall", tostring(err))
        end
        return false, err
    end
    return true, err
end

function AFN.InitializeAll()
    if AFN.STATE.initialized then
        return
    end
    local i
    for i = 1, table.getn(AFN.MODULE_ORDER) do
        local name = AFN.MODULE_ORDER[i]
        local mod = AFN.MODULES[name]
        if mod and not mod._initialized and type(mod.Initialize) == "function" then
            local ok = AFN.SafeCall(mod.Initialize, mod)
            if ok then
                mod._initialized = true
                mod._failed = false
            else
                mod._failed = true
            end
        end
    end
    AFN.STATE.initialized = true
end

function AFN.EnableAll()
    AFN.InitializeAll()
    local i
    for i = 1, table.getn(AFN.MODULE_ORDER) do
        local name = AFN.MODULE_ORDER[i]
        local mod = AFN.MODULES[name]
        if mod and not mod._enabled and type(mod.Enable) == "function" then
            local ok = AFN.SafeCall(mod.Enable, mod)
            if ok then
                mod._enabled = true
                mod._failed = false
            else
                mod._failed = true
            end
        end
    end
    AFN.STATE.enabled = true
end

function AFN.DisableAll()
    local i
    for i = table.getn(AFN.MODULE_ORDER), 1, -1 do
        local name = AFN.MODULE_ORDER[i]
        local mod = AFN.MODULES[name]
        if mod and mod._enabled and type(mod.Disable) == "function" then
            AFN.SafeCall(mod.Disable, mod)
            mod._enabled = false
        end
    end
    AFN.STATE.enabled = false
end

function AFN.DisposeAll()
    AFN.DisableAll()
    local i
    for i = table.getn(AFN.MODULE_ORDER), 1, -1 do
        local name = AFN.MODULE_ORDER[i]
        local mod = AFN.MODULES[name]
        if mod and type(mod.Dispose) == "function" then
            AFN.SafeCall(mod.Dispose, mod)
            mod._initialized = false
        end
    end
    AFN.STATE.initialized = false
end

function AFN.Print(msg)
    local text = "|cff59c3ff[AFN]|r " .. tostring(msg or "")
    if DEFAULT_CHAT_FRAME and DEFAULT_CHAT_FRAME.AddMessage then
        DEFAULT_CHAT_FRAME:AddMessage(text)
    end
end
