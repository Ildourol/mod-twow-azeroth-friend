-- AzerothFriendNext: Core/Extensions.lua (V5 Feature J)
-- Documented local extension registration API with version negotiation,
-- error isolation, and clean unload/disable. Zero downloaded code execution.

local Extensions = {
    API_VERSION = 1,
    _registered = {},
}

AFN.Extensions = Extensions

function Extensions.Register(id, apiVersion, spec)
    local key = AFN.Compat.Trim(tostring(id or ""))
    if key == "" or type(spec) ~= "table" then
        return false, "invalid_extension"
    end
    if tonumber(apiVersion) ~= Extensions.API_VERSION then
        return false, "api_version_mismatch"
    end
    if Extensions._registered[key] then
        return false, "already_registered"
    end
    Extensions._registered[key] = {
        id = key,
        version = tostring(spec.version or "0.1.0"),
        onEnable = spec.onEnable,
        onDisable = spec.onDisable,
        enabled = false,
    }
    if type(spec.onEnable) == "function" then
        local ok, err = AFN.SafeCall(spec.onEnable, AFN)
        if ok then
            Extensions._registered[key].enabled = true
        else
            -- V6 3.7: Roll back registration on enable failure so clean retry is possible.
            Extensions._registered[key] = nil
            return false, "enable_failed:" .. tostring(err)
        end
    else
        Extensions._registered[key].enabled = true
    end
    return true, nil
end

function Extensions.Unregister(id)
    local ext = Extensions._registered[tostring(id or "")]
    if not ext then return false end
    if ext.enabled and type(ext.onDisable) == "function" then
        AFN.SafeCall(ext.onDisable, AFN)
    end
    Extensions._registered[ext.id] = nil
    return true
end

function Extensions.List()
    local out = {}
    local _, ext
    for _, ext in pairs(Extensions._registered) do
        table.insert(out, { id = ext.id, version = ext.version, enabled = ext.enabled })
    end
    table.sort(out, function(a, b) return a.id < b.id end)
    return out
end
