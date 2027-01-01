-- AzerothFriendNext: Core/Milestones.lua (V5 Feature H)
-- Addon-local personal progression & adventure milestones (NOT server achievements).

local Milestones = {}
AFN.Milestones = Milestones

function Milestones.Complete(id, title, note)
    local key = AFN.Compat.Trim(tostring(id or ""))
    if key == "" then return false end
    local cdb = AFN.Persistence.GetChar()
    if cdb.milestones[key] and cdb.milestones[key].done then
        -- Deduplicate repeated events: never double-complete.
        return false
    end
    cdb.milestones[key] = {
        id = key,
        title = AFN.Compat.EscapeSingleLine(title or key, 80),
        note = AFN.Compat.EscapeSingleLine(note or "", 160),
        done = true,
        localOnly = true,
        ts = AFN.Compat.DateStr(),
    }
    AFN.Store.AddNotification("info", "milestone", "[Local Milestone] " .. tostring(title or key))
    AFN.Store.MarkDirty("milestones")
    return true
end

function Milestones.List()
    local cdb = AFN.Persistence.GetChar()
    local out = {}
    local _, rec
    for _, rec in pairs(cdb.milestones) do
        table.insert(out, rec)
    end
    table.sort(out, function(a, b) return tostring(a.ts) > tostring(b.ts) end)
    return out
end

function Milestones.Reset()
    AFN.Persistence.GetChar().milestones = {}
    AFN.Store.MarkDirty("milestones")
end
