-- AzerothFriendNext: Events.lua
-- Bounded internal pub/sub event bus plus WoW 1.12.1 frame event bridge.

local Events = {
    _listeners = {},
    _nextId = 1,
    _frame = nil,
    _wowEvents = {},
}

AFN.Events = Events

function Events.On(eventName, callback, owner)
    if type(eventName) ~= "string" or type(callback) ~= "function" then
        return 0
    end
    if not Events._listeners[eventName] then
        Events._listeners[eventName] = {}
    end
    local id = Events._nextId
    Events._nextId = id + 1
    table.insert(Events._listeners[eventName], {
        id = id,
        fn = callback,
        owner = owner,
        once = false,
    })
    return id
end

function Events.Once(eventName, callback, owner)
    local id = Events.On(eventName, callback, owner)
    if id > 0 then
        local list = Events._listeners[eventName]
        list[table.getn(list)].once = true
    end
    return id
end

function Events.Off(eventName, idOrOwner)
    local list = Events._listeners[eventName]
    if not list then
        return
    end
    local i
    for i = table.getn(list), 1, -1 do
        local entry = list[i]
        if entry.id == idOrOwner or (idOrOwner ~= nil and entry.owner == idOrOwner) then
            table.remove(list, i)
        end
    end
end

function Events.OffOwner(owner)
    if owner == nil then
        return
    end
    local evName, list
    for evName, list in pairs(Events._listeners) do
        local i
        for i = table.getn(list), 1, -1 do
            if list[i].owner == owner then
                table.remove(list, i)
            end
        end
    end
end

function Events.Emit(eventName, a1, a2, a3, a4, a5)
    if AFN.Diagnostics and AFN.Diagnostics.CountEvent then
        AFN.Diagnostics.CountEvent(eventName)
    end
    local list = Events._listeners[eventName]
    if not list then
        return
    end
    -- Snapshot so listeners can unsubscribe safely during emit.
    local snapshot = {}
    local i
    for i = 1, table.getn(list) do
        table.insert(snapshot, list[i])
    end
    for i = 1, table.getn(snapshot) do
        local entry = snapshot[i]
        if entry.once then
            Events.Off(eventName, entry.id)
        end
        AFN.SafeCall(entry.fn, a1, a2, a3, a4, a5)
    end
end

function Events.EnsureFrame()
    if Events._frame or type(CreateFrame) ~= "function" then
        return Events._frame
    end
    local f = CreateFrame("Frame", "AzerothFriendNextEventFrame")
    f:SetScript("OnEvent", function()
        -- Vanilla 1.12.1 uses global `event` and `arg1`..`arg9`.
        Events.Emit("WOW_" .. tostring(event), arg1, arg2, arg3, arg4, arg5)
    end)
    Events._frame = f
    return f
end

function Events.RegisterWoWEvent(wowEvent)
    local f = Events.EnsureFrame()
    if not f then
        return false
    end
    if not Events._wowEvents[wowEvent] then
        local ok, err = pcall(function() f:RegisterEvent(wowEvent) end)
        if ok then
            Events._wowEvents[wowEvent] = true
        elseif AFN.Diagnostics and AFN.Diagnostics.RecordError then
            AFN.Diagnostics.RecordError("event_register", tostring(wowEvent) .. ": " .. tostring(err))
        end
        return ok
    end
    return true
end

function Events.UnregisterAllWoWEvents()
    if Events._frame then
        pcall(function() Events._frame:UnregisterAllEvents() end)
    end
    Events._wowEvents = {}
end

function Events.ClearAll()
    Events._listeners = {}
    Events.UnregisterAllWoWEvents()
end

AFN.RegisterModule("Events", {
    Dispose = function()
        Events.ClearAll()
    end,
})
