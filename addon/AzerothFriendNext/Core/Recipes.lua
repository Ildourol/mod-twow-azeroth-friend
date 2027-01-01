-- AzerothFriendNext: Recipes.lua
-- Declarative local reminder routines (allowlisted triggers only).
-- ZERO unattended server mutations: every suggestion requires explicit user action.

local Recipes = {
    ALLOWLIST_TRIGGERS = {
        on_death = "Suggest regroup & recovery after death",
        on_low_bags = "Remind to clear bags or vendor items",
        on_zone_change = "Remind to check active goals for new zone",
        on_group_join = "Remind to confirm tank/healer/DPS roles",
    },
    _cooldowns = {},
}

AFN.Recipes = Recipes

function Recipes.Add(id, trigger, message, cooldownSec)
    if not Recipes.ALLOWLIST_TRIGGERS[trigger] then
        return false, "trigger_not_allowlisted"
    end
    local db = AFN.Persistence.GetAccount()
    db.recipes[tostring(id)] = {
        id = tostring(id),
        trigger = trigger,
        message = AFN.Compat.EscapeSingleLine(message, 160),
        cooldownSec = AFN.Compat.Clamp(cooldownSec or 60, 10, 3600),
        enabled = true,
        firedCount = 0,
    }
    return true, nil
end

function Recipes.EvaluateTrigger(trigger)
    local db = AFN.Persistence.GetAccount()
    local now = AFN.Compat.Now()
    local fired = 0
    local id, r
    for id, r in pairs(db.recipes) do
        if r.enabled and r.trigger == trigger then
            local last = Recipes._cooldowns[id] or 0
            if now == 0 or (now - last) >= (r.cooldownSec or 60) then
                Recipes._cooldowns[id] = now
                r.firedCount = (r.firedCount or 0) + 1
                AFN.Store.AddNotification("info", "recipe", "[Reminder] " .. tostring(r.message))
                fired = fired + 1
            end
        end
    end
    return fired
end

function Recipes.List()
    local db = AFN.Persistence.GetAccount()
    local out = {}
    local _, r
    for _, r in pairs(db.recipes) do
        table.insert(out, r)
    end
    table.sort(out, function(a, b) return tostring(a.id) < tostring(b.id) end)
    return out
end

function Recipes.Toggle(id)
    local db = AFN.Persistence.GetAccount()
    if db.recipes[id] then
        db.recipes[id].enabled = not db.recipes[id].enabled
        return true
    end
    return false
end

function Recipes.Delete(id)
    local db = AFN.Persistence.GetAccount()
    if db.recipes[id] then
        db.recipes[id] = nil
        return true
    end
    return false
end
