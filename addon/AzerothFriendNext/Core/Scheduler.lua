-- AzerothFriendNext: Scheduler.lua
-- Idle-safe coalesced timer scheduler for Vanilla 1.12.1 (replaces C_Timer).
-- Stops its OnUpdate script automatically whenever no tasks are queued.

local Scheduler = {
    _frame = nil,
    _tasks = {},
    _nextId = 1,
    _active = false,
}

AFN.Scheduler = Scheduler

local function UpdateFrameScript()
    if not Scheduler._frame then
        return
    end
    if table.getn(Scheduler._tasks) == 0 then
        if Scheduler._active then
            Scheduler._frame:SetScript("OnUpdate", nil)
            Scheduler._active = false
        end
    else
        if not Scheduler._active then
            Scheduler._frame:SetScript("OnUpdate", Scheduler.OnUpdate)
            Scheduler._active = true
        end
    end
end

function Scheduler.EnsureFrame()
    if Scheduler._frame or type(CreateFrame) ~= "function" then
        return Scheduler._frame
    end
    Scheduler._frame = CreateFrame("Frame", "AzerothFriendNextSchedulerFrame")
    return Scheduler._frame
end

function Scheduler.After(delaySec, fn, key)
    if type(fn) ~= "function" then
        return 0
    end
    if key ~= nil then
        Scheduler.CancelByKey(key)
    end
    local id = Scheduler._nextId
    Scheduler._nextId = id + 1
    local d = tonumber(delaySec) or 0
    if d < 0 then
        d = 0
    end
    table.insert(Scheduler._tasks, {
        id = id,
        key = key,
        remaining = d,
        interval = nil,
        fn = fn,
    })
    Scheduler.EnsureFrame()
    UpdateFrameScript()
    return id
end

function Scheduler.Every(intervalSec, fn, key)
    if type(fn) ~= "function" then
        return 0
    end
    if key ~= nil then
        Scheduler.CancelByKey(key)
    end
    local id = Scheduler._nextId
    Scheduler._nextId = id + 1
    local iv = tonumber(intervalSec) or 1
    if iv < 0.2 then
        -- Enforce <= 5 Hz refresh budget.
        iv = 0.2
    end
    table.insert(Scheduler._tasks, {
        id = id,
        key = key,
        remaining = iv,
        interval = iv,
        fn = fn,
    })
    Scheduler.EnsureFrame()
    UpdateFrameScript()
    return id
end

function Scheduler.Cancel(id)
    local i
    for i = table.getn(Scheduler._tasks), 1, -1 do
        if Scheduler._tasks[i].id == id then
            table.remove(Scheduler._tasks, i)
        end
    end
    UpdateFrameScript()
end

function Scheduler.CancelByKey(key)
    if key == nil then
        return
    end
    local i
    for i = table.getn(Scheduler._tasks), 1, -1 do
        if Scheduler._tasks[i].key == key then
            table.remove(Scheduler._tasks, i)
        end
    end
    UpdateFrameScript()
end

function Scheduler.QueueCount()
    return table.getn(Scheduler._tasks)
end

function Scheduler.OnUpdate()
    local elapsed = tonumber(arg1) or 0
    local due = {}
    local i
    for i = table.getn(Scheduler._tasks), 1, -1 do
        local t = Scheduler._tasks[i]
        t.remaining = t.remaining - elapsed
        if t.remaining <= 0 then
            table.insert(due, t)
            if t.interval then
                t.remaining = t.interval
            else
                table.remove(Scheduler._tasks, i)
            end
        end
    end
    for i = 1, table.getn(due) do
        AFN.SafeCall(due[i].fn)
    end
    UpdateFrameScript()
end

function Scheduler.ClearAll()
    Scheduler._tasks = {}
    UpdateFrameScript()
end

AFN.RegisterModule("Scheduler", {
    Disable = function()
        Scheduler.ClearAll()
    end,
    Dispose = function()
        Scheduler.ClearAll()
    end,
})
