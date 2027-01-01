-- AzerothFriendNext: RuntimeInit.lua (V6 3.4 Single Registration & Clean Lifecycle)
-- Exactly one AFN.RegisterModule("RuntimeInit", ...) with idempotent Enable/Disable/Dispose.

local _lastAutoSync = {}

local function ScheduleUiRefresh()
    AFN.Scheduler.After(0.10, function()
        if AFN.WindowManager and AFN.WindowManager.frame and AFN.WindowManager.frame:IsShown() then
            AFN.Navigation.RefreshActive()
        end
        if AFN.HUD and AFN.HUD.Refresh then
            AFN.HUD.Refresh()
        end
    end, "ui_refresh")
end

local function OnTargetChangedReactive()
    AFN.Store.RefreshObserved()
    local target = (AFN.Transport and AFN.Transport.GetTargetedBotName) and AFN.Transport.GetTargetedBotName() or nil
    if target then
        AFN.Store.SetSelectedBot(target)
        if AFN.Dossier then
            AFN.Dossier.TouchRecent(target)
        end
        -- Proactive throttled brain sync (at most once per 30s, owned bots only).
        local rec = AFN.Store.server.bots[target]
        local now = AFN.Compat.Now()
        if rec and rec.owned and now > 0 and (now - (_lastAutoSync[target] or 0)) >= 30 then
            _lastAutoSync[target] = now
            AFN.Transport.RequestBrain(target)
        end
    end
    if AFN.WindowManager and AFN.WindowManager.UpdateHeader then
        AFN.WindowManager.UpdateHeader()
    end
    if AFN.HUD and AFN.HUD.Refresh then
        AFN.HUD.Refresh()
    end
end

local function HandleSlash(msg)
    local raw = AFN.Compat.Trim(tostring(msg or ""))
    local cmd = string.lower(raw)
    if cmd == "" or cmd == "toggle" or cmd == "show" then
        AFN.ToggleMainWindow()
    elseif cmd == "hud" then
        AFN.HUD.Toggle()
    elseif cmd == "reset" then
        AFN.WindowManager.ResetPosition()
    elseif cmd == "diag" then
        AFN.ShowMainWindow("diagnostics")
    elseif cmd == "selftest" then
        local ok, summary = AFN.Diagnostics.RunSelfTest()
        AFN.Print((ok and "Self-Test PASS: " or "Self-Test ISSUES: ") .. tostring(summary))
    elseif cmd == "brain" or cmd == "roster" or cmd == "dialogue" or cmd == "goals" or
           cmd == "combat" or cmd == "adventure" or cmd == "map" or cmd == "character" or
           cmd == "operations" or cmd == "settings" or cmd == "help" or cmd == "dashboard" then
        if cmd == "brain" then
            AFN.ShowMainWindow("personality")
        else
            AFN.ShowMainWindow(cmd)
        end
    elseif cmd == "sync" then
        AFN.Transport.Handshake()
        if AFN.Store.GetSelectedBot() then
            AFN.Transport.RequestBrain()
        end
        AFN.Print("Sent read-only sync requests.")
    else
        AFN.Print("Usage: /afn [hud|brain|roster|dialogue|goals|combat|adventure|map|character|operations|settings|help|diag|selftest|sync|reset]")
    end
end

local function AttachListeners()
    -- Detach first so repeated Enable() calls never duplicate handlers.
    AFN.Events.OffOwner("RuntimeInit")

    AFN.Events.RegisterWoWEvent("VARIABLES_LOADED")
    AFN.Events.RegisterWoWEvent("PLAYER_LOGIN")
    AFN.Events.RegisterWoWEvent("PLAYER_LOGOUT")
    AFN.Events.RegisterWoWEvent("PLAYER_ENTERING_WORLD")
    AFN.Events.RegisterWoWEvent("CHAT_MSG_SYSTEM")
    AFN.Events.RegisterWoWEvent("CHAT_MSG_ADDON")
    AFN.Events.RegisterWoWEvent("ZONE_CHANGED_NEW_AREA")
    AFN.Events.RegisterWoWEvent("PARTY_MEMBERS_CHANGED")
    AFN.Events.RegisterWoWEvent("PLAYER_TARGET_CHANGED")
    AFN.Events.RegisterWoWEvent("PLAYER_DEAD")

    AFN.Events.On("WOW_VARIABLES_LOADED", function()
        AFN.Persistence.Load()
    end, "RuntimeInit")

    AFN.Events.On("WOW_PLAYER_LOGIN", function()
        AFN.Persistence.Load()
        AFN.EnableAll()
        AFN.Store.RefreshObserved()
        if AFN.Persistence.GetAccount().ui.showHud and AFN.HUD then
            local hf = AFN.HUD.Ensure()
            if hf then
                hf:Show()
                AFN.HUD.Refresh()
            end
        end
        AFN.SessionRecorder.Record("login", "Player logged in")
        AFN.Compat.RegisterSlash("AZEROTHFRIENDNEXT", { "/afn", "/azerothfriendnext" }, HandleSlash)
        AFN.Print("Loaded v" .. AFN.VERSION .. " - type /afn to open.")
    end, "RuntimeInit")

    AFN.Events.On("WOW_PLAYER_ENTERING_WORLD", function()
        AFN.STATE.inWorld = true
        if not AFN.STATE.enabled then
            AFN.EnableAll()
        end
        AFN.Store.RefreshObserved()
        AFN.Store.ClearPendingIntents()
        AFN.Transport.Handshake()
    end, "RuntimeInit")

    AFN.Events.On("WOW_PLAYER_LOGOUT", function()
        AFN.STATE.inWorld = false
        AFN.DisableAll()
    end, "RuntimeInit")

    AFN.Events.On("WOW_ZONE_CHANGED_NEW_AREA", function()
        AFN.Store.RefreshObserved()
        AFN.Recipes.EvaluateTrigger("on_zone_change")
    end, "RuntimeInit")

    AFN.Events.On("WOW_PARTY_MEMBERS_CHANGED", function()
        AFN.Store.RefreshObserved()
        if AFN.Store.observed.inGroup then
            AFN.Recipes.EvaluateTrigger("on_group_join")
        end
    end, "RuntimeInit")

    AFN.Events.On("WOW_PLAYER_TARGET_CHANGED", OnTargetChangedReactive, "RuntimeInit")

    AFN.Events.On("WOW_PLAYER_DEAD", function()
        AFN.Store.RefreshObserved()
        AFN.Recipes.EvaluateTrigger("on_death")
        AFN.SessionRecorder.Record("death", "Player died")
    end, "RuntimeInit")

    AFN.Events.On("STORE_CHANGED", ScheduleUiRefresh, "RuntimeInit")
end

AttachListeners()

AFN.RegisterModule("RuntimeInit", {
    Enable = AttachListeners,
    Disable = function()
        AFN.Events.OffOwner("RuntimeInit")
    end,
    Dispose = function()
        AFN.Events.OffOwner("RuntimeInit")
    end,
})
