-- AzerothFriendNext: SessionRecorder.lua
-- Read-only bounded timeline recorder for observable events & user notes.
-- Never re-executes commands during replay.

local SessionRecorder = {
    MAX_ENTRIES = 300,
}

AFN.SessionRecorder = SessionRecorder

function SessionRecorder.Record(kind, detail)
    local cdb = AFN.Persistence.GetChar()
    local entry = {
        ts = AFN.Compat.TimestampStr(),
        kind = tostring(kind or "event"),
        detail = AFN.Compat.EscapeSingleLine(detail, 180),
        zone = AFN.Store.observed.zone or "",
    }
    table.insert(cdb.sessionEvents, entry)
    while table.getn(cdb.sessionEvents) > SessionRecorder.MAX_ENTRIES do
        table.remove(cdb.sessionEvents, 1)
    end
    AFN.Store.MarkDirty("session")
    return entry
end

function SessionRecorder.GetEntries(filterKind)
    local cdb = AFN.Persistence.GetChar()
    local out = {}
    local i
    for i = 1, table.getn(cdb.sessionEvents) do
        local e = cdb.sessionEvents[i]
        if not filterKind or filterKind == "all" or e.kind == filterKind then
            table.insert(out, e)
        end
    end
    return out
end

function SessionRecorder.Clear()
    local cdb = AFN.Persistence.GetChar()
    cdb.sessionEvents = {}
    AFN.Store.MarkDirty("session")
end

function SessionRecorder.ExportText()
    local cdb = AFN.Persistence.GetChar()
    local lines = { "AzerothFriendNext Session Summary (Read-Only)" }
    local i
    for i = 1, table.getn(cdb.sessionEvents) do
        local e = cdb.sessionEvents[i]
        table.insert(lines, "[" .. tostring(e.ts) .. "] (" .. tostring(e.kind) .. ") " .. tostring(e.detail))
    end
    return table.concat(lines, "\n")
end
