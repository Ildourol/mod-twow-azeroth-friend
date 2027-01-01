-- AzerothFriendNext: Persistence.lua
-- Fresh SavedVariables schema (AzerothFriendNextDB / AzerothFriendNextCharDB).
-- Strict type/range validation, migrations, corrupt repair, and safe import/export.
-- Zero loadstring / eval / executable deserialization.

local Persistence = {
    SCHEMA_VERSION = 2,
    MAX_IMPORT_BYTES = 16384,
    MIGRATIONS = {},
}

AFN.Persistence = Persistence

local function DefaultAccountDB()
    return {
        schemaVersion = Persistence.SCHEMA_VERSION,
        ui = {
            scale = 1.0,
            alpha = 0.95,
            locked = false,
            compactMode = false,
            highContrast = false,
            reducedMotion = false,
            fontOffset = 0,
            showMinimap = true,
            minimapAngle = 220,
            showHud = false,
            windowPos = nil,
            hudPos = nil,
        },
        prefs = {
            simpleMode = false,
            quietMode = false,
            soundAlerts = false,
            firstRunCompleted = false,
            locale = "enUS",
            dialogueRetention = 120,
            autoRefreshSec = 0, -- 0 = manual/event-only (no idle polling)
            notifyCategories = {
                combat = true,
                social = true,
                goals = true,
                system = true,
                errors = true,
            },
        },
        profiles = {},
        templates = {},
        favorites = {},
        recipes = {},
        integrations = {
            pfUI = true,
            pfQuest = true,
            tortoiseBots = true,
        },
    }
end

local function DefaultCharDB()
    return {
        schemaVersion = Persistence.SCHEMA_VERSION,
        selectedBot = nil,
        developerHint = false,
        bookmarks = {},
        localNotes = {},
        localGoals = {},
        checklists = {
            dungeonPrep = {
                { id = "repair", label = "Repair armor & weapons", done = false },
                { id = "food", label = "Pack food & water", done = false },
                { id = "ammo", label = "Check ammo / reagents", done = false },
                { id = "bags", label = "Clear bag space", done = false },
                { id = "roles", label = "Confirm tank / healer / DPS", done = false },
                { id = "quests", label = "Share dungeon quests", done = false },
            },
        },
        shoppingList = {},
        wishlist = {},
        mapPins = {},
        partyPresets = {},
        sessionEvents = {},
        recentCommands = {},
        companionProfiles = {},
        planningDrafts = {},
        -- V5 additive fields (preserved seamlessly across v1 -> v2 migration).
        dossierNotes = {},
        dossierTags = {},
        favorites = {},
        recentCompanions = {},
        playbooks = {},
        milestones = {},
        dialogueTemplates = {
            "Check your bags and repair if needed.",
            "Stay close and wait for my pull.",
            "Let us review our active quests.",
        },
        dialoguePins = {},
    }
end

local function MergeDefaults(dst, defaults)
    if type(dst) ~= "table" then
        return AFN.Compat.DeepCopy(defaults)
    end
    local k, v
    for k, v in pairs(defaults) do
        if dst[k] == nil then
            dst[k] = AFN.Compat.DeepCopy(v)
        elseif type(v) == "table" and type(dst[k]) == "table" then
            MergeDefaults(dst[k], v)
        elseif type(v) ~= type(dst[k]) then
            dst[k] = AFN.Compat.DeepCopy(v)
        end
    end
    return dst
end

local function ValidateRanges(db)
    db.ui.scale = AFN.Compat.Clamp(db.ui.scale, 0.7, 1.5)
    db.ui.alpha = AFN.Compat.Clamp(db.ui.alpha, 0.5, 1.0)
    db.ui.fontOffset = AFN.Compat.Clamp(db.ui.fontOffset, -2, 4)
    db.ui.minimapAngle = AFN.Compat.Clamp(db.ui.minimapAngle, 0, 360)
    db.prefs.dialogueRetention = AFN.Compat.Clamp(db.prefs.dialogueRetention, 20, 300)
    db.prefs.autoRefreshSec = AFN.Compat.Clamp(db.prefs.autoRefreshSec, 0, 60)
end

function Persistence.Load()
    local repaired = false
    if type(AzerothFriendNextDB) ~= "table" then
        if AzerothFriendNextDB ~= nil then
            repaired = true
        end
        AzerothFriendNextDB = DefaultAccountDB()
    end
    if type(AzerothFriendNextCharDB) ~= "table" then
        if AzerothFriendNextCharDB ~= nil then
            repaired = true
        end
        AzerothFriendNextCharDB = DefaultCharDB()
    end

    AzerothFriendNextDB = MergeDefaults(AzerothFriendNextDB, DefaultAccountDB())
    AzerothFriendNextCharDB = MergeDefaults(AzerothFriendNextCharDB, DefaultCharDB())

    -- V6 3.5: Independent account & character schema checks; NEVER downgrade future versions
    -- and NEVER advance version if a migration fails.
    local accVer = tonumber(AzerothFriendNextDB.schemaVersion) or 1
    if accVer < Persistence.SCHEMA_VERSION then
        local stagedAcc = AFN.Compat.DeepCopy(AzerothFriendNextDB)
        local okAll = true
        while accVer < Persistence.SCHEMA_VERSION do
            local fn = Persistence.MIGRATIONS[accVer]
            if type(fn) == "function" then
                local ok = AFN.SafeCall(fn, stagedAcc, AzerothFriendNextCharDB)
                if not ok then
                    okAll = false
                    AFN.Store.AddNotification("error", "persistence", "Account migration v" .. tostring(accVer) .. " failed; keeping previous schema.")
                    break
                end
            end
            accVer = accVer + 1
        end
        if okAll then
            stagedAcc.schemaVersion = Persistence.SCHEMA_VERSION
            AzerothFriendNextDB = stagedAcc
        end
    elseif accVer > Persistence.SCHEMA_VERSION then
        AFN.Store.AddNotification("warn", "persistence", "Newer SavedVariables schema detected (v" .. tostring(accVer) .. "); skipping downgrade.")
    end

    local charVer = tonumber(AzerothFriendNextCharDB.schemaVersion) or 1
    if charVer < Persistence.SCHEMA_VERSION then
        AzerothFriendNextCharDB.schemaVersion = Persistence.SCHEMA_VERSION
    end

    ValidateRanges(AzerothFriendNextDB)

    if AzerothFriendNextCharDB.selectedBot then
        AFN.Store.SetSelectedBot(AzerothFriendNextCharDB.selectedBot)
    end
    if AFN.Localization and AzerothFriendNextDB.prefs.locale then
        AFN.Localization.SetLocale(AzerothFriendNextDB.prefs.locale)
    end
    if repaired then
        AFN.Store.AddNotification("warn", "system", "Repaired invalid SavedVariables with safe defaults.")
    end
end

function Persistence.GetAccount()
    if type(AzerothFriendNextDB) ~= "table" then
        AzerothFriendNextDB = DefaultAccountDB()
    end
    return AzerothFriendNextDB
end

function Persistence.GetChar()
    if type(AzerothFriendNextCharDB) ~= "table" then
        AzerothFriendNextCharDB = DefaultCharDB()
    end
    return AzerothFriendNextCharDB
end

function Persistence.ResetAccount()
    AzerothFriendNextDB = DefaultAccountDB()
    AFN.Store.MarkDirty("settings")
end

function Persistence.ResetChar()
    AzerothFriendNextCharDB = DefaultCharDB()
    AFN.Store.SetSelectedBot(nil)
    AFN.Store.MarkDirty("settings")
end

-- Safe declarative key=value exporter (no executable Lua, no credentials).
function Persistence.ExportSettingsText()
    local db = Persistence.GetAccount()
    local lines = {
        "AFN_PROFILE_V1",
        "scale=" .. tostring(db.ui.scale),
        "alpha=" .. tostring(db.ui.alpha),
        "locked=" .. (db.ui.locked and "1" or "0"),
        "compactMode=" .. (db.ui.compactMode and "1" or "0"),
        "highContrast=" .. (db.ui.highContrast and "1" or "0"),
        "reducedMotion=" .. (db.ui.reducedMotion and "1" or "0"),
        "simpleMode=" .. (db.prefs.simpleMode and "1" or "0"),
        "quietMode=" .. (db.prefs.quietMode and "1" or "0"),
        "dialogueRetention=" .. tostring(db.prefs.dialogueRetention),
        "autoRefreshSec=" .. tostring(db.prefs.autoRefreshSec),
    }
    return table.concat(lines, ";")
end

-- Strict bounded importer (rejects oversized, malformed, or unknown keys).
function Persistence.ImportSettingsText(raw)
    if type(raw) ~= "string" then
        return false, "invalid_input"
    end
    if string.len(raw) > Persistence.MAX_IMPORT_BYTES then
        return false, "payload_too_large"
    end
    local parts = AFN.Compat.Split(AFN.Compat.Trim(raw), ";")
    if table.getn(parts) < 2 or parts[1] ~= "AFN_PROFILE_V1" then
        return false, "invalid_header"
    end
    -- V6 3.5: Stage import onto a deep copy so malformed input rolls back atomically.
    local db = Persistence.GetAccount()
    local staged = AFN.Compat.DeepCopy(db)
    local applied = 0
    local i
    for i = 2, table.getn(parts) do
        local entry = AFN.Compat.Trim(parts[i])
        if entry ~= "" then
            local eq = string.find(entry, "=", 1, true)
            if not eq then
                return false, "malformed_pair"
            end
            local k = string.sub(entry, 1, eq - 1)
            local v = string.sub(entry, eq + 1)
            if k == "scale" then
                staged.ui.scale = AFN.Compat.Clamp(tonumber(v) or 1.0, 0.7, 1.5)
                applied = applied + 1
            elseif k == "alpha" then
                staged.ui.alpha = AFN.Compat.Clamp(tonumber(v) or 0.95, 0.5, 1.0)
                applied = applied + 1
            elseif k == "locked" then
                staged.ui.locked = (v == "1")
                applied = applied + 1
            elseif k == "compactMode" then
                staged.ui.compactMode = (v == "1")
                applied = applied + 1
            elseif k == "highContrast" then
                staged.ui.highContrast = (v == "1")
                applied = applied + 1
            elseif k == "reducedMotion" then
                staged.ui.reducedMotion = (v == "1")
                applied = applied + 1
            elseif k == "simpleMode" then
                staged.prefs.simpleMode = (v == "1")
                applied = applied + 1
            elseif k == "quietMode" then
                staged.prefs.quietMode = (v == "1")
                applied = applied + 1
            elseif k == "dialogueRetention" then
                staged.prefs.dialogueRetention = AFN.Compat.Clamp(tonumber(v) or 120, 20, 300)
                applied = applied + 1
            elseif k == "autoRefreshSec" then
                staged.prefs.autoRefreshSec = AFN.Compat.Clamp(tonumber(v) or 0, 0, 60)
                applied = applied + 1
            else
                return false, "unknown_key:" .. AFN.Compat.EscapeSingleLine(k, 24)
            end
        end
    end
    ValidateRanges(staged)
    AzerothFriendNextDB = staged
    AFN.Store.MarkDirty("settings")
    return true, "imported:" .. tostring(applied)
end
