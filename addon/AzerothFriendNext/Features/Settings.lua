-- AzerothFriendNext: Features/Settings.lua (Feature O, Q, U + Profiles & Recipes UI)
-- Accessibility, privacy, layout lock/reset, saved presets, reminder recipes,
-- and safe declarative import/export.

local Settings = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Settings, Profiles & Recipes" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local btns = {
        { label = "Lock/Unlock", fn = function() local d = AFN.Persistence.GetAccount(); d.ui.locked = not d.ui.locked; AFN.WindowManager.ApplyAppearance(); AFN.Navigation.RefreshActive() end },
        { label = "High Contrast", fn = function() local d = AFN.Persistence.GetAccount(); d.ui.highContrast = not d.ui.highContrast; AFN.WindowManager.ApplyAppearance(); AFN.Navigation.RefreshActive() end },
        { label = "Quiet Mode", fn = function() local d = AFN.Persistence.GetAccount(); d.prefs.quietMode = not d.prefs.quietMode; AFN.Navigation.RefreshActive() end },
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

    -- Profiles & Recipes row
    local profEb = AFN.Widgets.CreateEditBox(panel, 170, 22)
    profEb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -68)
    Settings._refs.profileBox = profEb

    local bSaveP = AFN.Widgets.CreateButton(panel, "Save Preset", 88, 22, function()
        local ok, err = AFN.Profiles.Save(profEb:GetText())
        if not ok then AFN.Print("Preset error: " .. tostring(err)) end
        AFN.Navigation.RefreshActive()
    end)
    bSaveP:SetPoint("LEFT", profEb, "RIGHT", 6, 0)

    local bApplyP = AFN.Widgets.CreateButton(panel, "Apply Preset", 92, 22, function()
        local ok, err = AFN.Profiles.Apply(AFN.Compat.Trim(profEb:GetText()))
        if not ok then AFN.Print("Preset error: " .. tostring(err)) end
        AFN.Navigation.RefreshActive()
    end)
    bApplyP:SetPoint("LEFT", bSaveP, "RIGHT", 6, 0)

    local bDelP = AFN.Widgets.CreateButton(panel, "Del Preset", 78, 22, function()
        AFN.Profiles.Delete(AFN.Compat.Trim(profEb:GetText()))
        AFN.Navigation.RefreshActive()
    end)
    bDelP:SetPoint("LEFT", bApplyP, "RIGHT", 6, 0)

    local bAddRec = AFN.Widgets.CreateButton(panel, "Add Death Tip", 98, 22, function()
        AFN.Recipes.Add("death_regroup", "on_death", "Check repairs and regroup with companions.", 60)
        AFN.Navigation.RefreshActive()
    end, "Add a local reminder recipe (never mutates server)")
    bAddRec:SetPoint("LEFT", bDelP, "RIGHT", 8, 0)

    local bTogRec = AFN.Widgets.CreateButton(panel, "Toggle Tip", 82, 22, function()
        local list = AFN.Recipes.List()
        if list[1] then
            AFN.Recipes.Toggle(list[1].id)
            AFN.Navigation.RefreshActive()
        end
    end, "Toggle the first saved reminder recipe")
    bTogRec:SetPoint("LEFT", bAddRec, "RIGHT", 6, 0)

    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_SMALL, "Safe Profile Import / Export (AFN_PROFILE_V1; zero loadstring):", "TOPLEFT", panel, "TOPLEFT", 8, -98)
    local eb = AFN.Widgets.CreateEditBox(panel, 560, 24)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -116)
    Settings._refs.importBox = eb

    local btnImport = AFN.Widgets.CreateButton(panel, "Import", 96, 24, function()
        local ok, msg = AFN.Persistence.ImportSettingsText(eb:GetText())
        AFN.Print((ok and "OK: " or "Rejected: ") .. tostring(msg))
        AFN.WindowManager.ApplyAppearance()
        AFN.Navigation.RefreshActive()
    end)
    btnImport:SetPoint("LEFT", eb, "RIGHT", 8, 0)

    Settings._refs.info = AFN.Widgets.CreateTextArea(panel, 668, 274, 8, -150, 16)
end

local function Refresh()
    if not Settings._refs.info then return end
    local db = AFN.Persistence.GetAccount()
    local cdb = AFN.Persistence.GetChar()
    local lines = {
        "Schema Version: " .. tostring(db.schemaVersion),
        "Window Locked: " .. (db.ui.locked and "YES" or "NO") .. " | Scale: " .. tostring(db.ui.scale) .. " | Alpha: " .. tostring(db.ui.alpha),
        "High Contrast: " .. (db.ui.highContrast and "ON" or "OFF") .. " | Quiet Mode: " .. (db.prefs.quietMode and "ON" or "OFF"),
        "Minimap Angle: " .. tostring(db.ui.minimapAngle or 220) .. " deg | Auto Refresh: " .. tostring(db.prefs.autoRefreshSec) .. "s (0 = event-only)",
        "Secrets stored locally: NONE (API keys stay server-side only).",
        "Saved Map Pins: " .. tostring(table.getn(cdb.mapPins or {})) .. " | Local Goals: " .. tostring(table.getn(cdb.localGoals or {})),
        "",
        AFN.Theme.HEX.CYAN .. "Layout Profiles (Presets)" .. AFN.Theme.HEX.RESET,
    }
    local profs = AFN.Profiles.List()
    if table.getn(profs) == 0 then
        table.insert(lines, "(none saved - type a name above and click Save Preset)")
    else
        table.insert(lines, table.concat(profs, ", "))
    end
    table.insert(lines, "")
    table.insert(lines, AFN.Theme.HEX.GOLD .. "Reminder Recipes (Local Only - Zero Server Mutations)" .. AFN.Theme.HEX.RESET)
    local recs = AFN.Recipes.List()
    if table.getn(recs) == 0 then
        table.insert(lines, "(none saved)")
    else
        local i
        for i = 1, table.getn(recs) do
            local r = recs[i]
            table.insert(lines, "- [" .. (r.enabled and "ON" or "OFF") .. "] " .. tostring(r.id) .. " (" .. tostring(r.trigger) .. "): " .. tostring(r.message))
        end
    end
    Settings._refs.info:SetLines(lines)
end

AFN.Navigation.RegisterTab("settings", "Settings", { build = Build, refresh = Refresh })
