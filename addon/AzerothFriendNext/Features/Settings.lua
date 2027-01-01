-- AzerothFriendNext: Features/Settings.lua (Feature O, Q & U)
-- Accessibility, privacy, layout lock/reset, profiles, and safe import/export.

local Settings = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Settings, Profiles & Privacy" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local db = AFN.Persistence.GetAccount()
    local btns = {
        { label = "Lock/Unlock", fn = function() db.ui.locked = not db.ui.locked; AFN.WindowManager.ApplyAppearance(); AFN.Navigation.RefreshActive() end },
        { label = "High Contrast", fn = function() db.ui.highContrast = not db.ui.highContrast; AFN.WindowManager.ApplyAppearance(); AFN.Navigation.RefreshActive() end },
        { label = "Quiet Mode", fn = function() db.prefs.quietMode = not db.prefs.quietMode; AFN.Navigation.RefreshActive() end },
        { label = "Reset Window", fn = function() AFN.WindowManager.ResetPosition() end },
        { label = "Export Profile", fn = function()
            local txt = AFN.Persistence.ExportSettingsText()
            if Settings._refs.importBox then Settings._refs.importBox:SetText(txt) end
            AFN.Print("Profile exported into the text box below (no secrets included).")
        end },
    }
    local i
    for i = 1, table.getn(btns) do
        local b = btns[i]
        local w = AFN.Widgets.CreateButton(panel, b.label, 122, 24, b.fn)
        w:SetPoint("TOPLEFT", panel, "TOPLEFT", 8 + (i - 1) * 128, -36)
    end

    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_SMALL, "Safe Profile Import / Export (AFN_PROFILE_V1; zero loadstring):", "TOPLEFT", panel, "TOPLEFT", 8, -72)
    local eb = AFN.Widgets.CreateEditBox(panel, 560, 24)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -92)
    Settings._refs.importBox = eb

    local btnImport = AFN.Widgets.CreateButton(panel, "Import", 96, 24, function()
        local ok, msg = AFN.Persistence.ImportSettingsText(eb:GetText())
        AFN.Print((ok and "OK: " or "Rejected: ") .. tostring(msg))
        AFN.WindowManager.ApplyAppearance()
        AFN.Navigation.RefreshActive()
    end)
    btnImport:SetPoint("LEFT", eb, "RIGHT", 8, 0)

    Settings._refs.info = AFN.Widgets.CreateTextArea(panel, 668, 298, 8, -130, 17)
end

local function Refresh()
    if not Settings._refs.info then return end
    local db = AFN.Persistence.GetAccount()
    local cdb = AFN.Persistence.GetChar()
    Settings._refs.info:SetLines({
        "Schema Version: " .. tostring(db.schemaVersion),
        "Window Locked: " .. (db.ui.locked and "YES" or "NO") .. " | Scale: " .. tostring(db.ui.scale) .. " | Alpha: " .. tostring(db.ui.alpha),
        "High Contrast: " .. (db.ui.highContrast and "ON" or "OFF") .. " | Quiet Mode: " .. (db.prefs.quietMode and "ON" or "OFF"),
        "Dialogue Retention: " .. tostring(db.prefs.dialogueRetention) .. " | Auto Refresh (sec): " .. tostring(db.prefs.autoRefreshSec) .. " (0 = event-only)",
        "SavedVariables Namespace: AzerothFriendNextDB / AzerothFriendNextCharDB",
        "Secrets stored locally: NONE (API keys stay server-side only).",
        "Saved Map Pins: " .. tostring(table.getn(cdb.mapPins or {})) .. " | Local Goals: " .. tostring(table.getn(cdb.localGoals or {})),
        "Automation Recipes: " .. tostring(table.getn(AFN.Recipes.List())) .. " (reminders only, no unattended mutations).",
    })
end

AFN.Navigation.RegisterTab("settings", "Settings", { build = Build, refresh = Refresh })
