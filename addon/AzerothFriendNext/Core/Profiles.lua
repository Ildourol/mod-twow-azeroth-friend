-- AzerothFriendNext: Profiles.lua
-- Account/character profile presets (layout preferences separated from server state).

local Profiles = {}
AFN.Profiles = Profiles

function Profiles.Save(name)
    local key = AFN.Compat.Trim(tostring(name or ""))
    if key == "" or string.len(key) > 32 then
        return false, "invalid_name"
    end
    local db = AFN.Persistence.GetAccount()
    db.profiles[key] = AFN.Compat.DeepCopy(db.ui)
    AFN.Store.AddNotification("info", "profiles", "Saved layout profile: " .. key)
    return true, nil
end

function Profiles.Apply(name)
    local db = AFN.Persistence.GetAccount()
    local preset = db.profiles[name]
    if type(preset) ~= "table" then
        return false, "not_found"
    end
    db.ui = AFN.Compat.DeepCopy(preset)
    AFN.Store.MarkDirty("settings")
    if AFN.WindowManager and AFN.WindowManager.ApplyAppearance then
        AFN.WindowManager.ApplyAppearance()
    end
    AFN.Store.AddNotification("info", "profiles", "Applied layout profile: " .. tostring(name))
    return true, nil
end

function Profiles.Delete(name)
    local db = AFN.Persistence.GetAccount()
    if db.profiles[name] then
        db.profiles[name] = nil
        AFN.Store.MarkDirty("settings")
        return true
    end
    return false
end

function Profiles.List()
    local db = AFN.Persistence.GetAccount()
    local out = {}
    local k
    for k in pairs(db.profiles) do
        table.insert(out, k)
    end
    table.sort(out)
    return out
end
