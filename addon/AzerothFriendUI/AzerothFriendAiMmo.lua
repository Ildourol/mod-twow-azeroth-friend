-- ============================================================================
-- AzerothFriendAiMmo.lua
-- AI-MMO Control Center UI (Turtle WoW 1.12.1 / Lua 5.0 / Interface 11200).
-- Pure 7-bit ASCII without BOM.
-- Strictly avoids Lua 5.1+ syntax: no #, no %, no gmatch, no ..., no _G.
-- ============================================================================

local MAX_LOGS = 100
local MAX_RECEIPTS = 6
local MAX_DIARY = 80
local ROLLUP_HOURS = 24

local COLORS = {
    HEADER  = "|cFF00BFFF",
    GOLD    = "|cFFFFD700",
    LABEL   = "|cFFAAAAAA",
    VALUE   = "|cFFFFFFFF",
    SUCCESS = "|cFF00FF66",
    WARNING = "|cFFFFFF00",
    ALERT   = "|cFFFF4444",
    CYAN    = "|cFF00E5FF",
    ORANGE  = "|cFFFF8800",
    MUTED   = "|cFF888888",
    PURPLE  = "|cFFB066FF",
    RESET   = "|r",
}

local DRIVE_DEFS = {
    { key = "progression",   label = "Progression",   r = 1.00, g = 0.84, b = 0.00 },
    { key = "wealth",        label = "Wealth",        r = 0.00, g = 0.90, b = 0.40 },
    { key = "pvp",           label = "PvP",           r = 1.00, g = 0.27, b = 0.27 },
    { key = "pve_group",     label = "PvE Group",     r = 0.25, g = 0.62, b = 1.00 },
    { key = "social_guild",  label = "Social/Guild",  r = 0.68, g = 0.38, b = 1.00 },
    { key = "chill_explore", label = "Chill/Explore", r = 0.00, g = 0.90, b = 1.00 },
}

local FLAG_DEFS = {
    { key = "enable",                 title = "Enable AI-MMO",           desc = "Master switch for AI-MMO autonomy" },
    { key = "local_drive",            title = "Local Drive",             desc = "Allow local heuristic drive engine" },
    { key = "drive_arbitration",      title = "Drive Arbitration",       desc = "Resolve competing bot goal priorities" },
    { key = "emergent_twinks",        title = "Emergent Twinks",         desc = "Allow organic twink bracket behavior" },
    { key = "chat_guard",             title = "Chat Guard",              desc = "Enforce cooldowns and anti-spam rules" },
    { key = "overnight_chat",         title = "Overnight Chat",          desc = "Keep quiet ambient chat while away" },
    { key = "strict_whisper_privacy", title = "Strict Whisper Privacy",  desc = "Never leak whispers to public router" },
    { key = "ewma_market",            title = "EWMA Market",             desc = "Price auction choices via player EWMA" },
    { key = "budget_fail_closed",     title = "Budget Fail-Closed",      desc = "Block paid calls when budget fails" },
    { key = "orphan_reaper",          title = "Orphan Reaper",           desc = "Auto-reclaim stale leases and tasks" },
    { key = "bg_cap",                 title = "BG Cap",                  desc = "Enforce max bots in battlegrounds" },
    { key = "raid_scaling",           title = "Raid Scaling",            desc = "Apply dynamic raid size quotas" },
    { key = "auto_fallback",          title = "Auto Fallback",           desc = "Fall back to local drive on errors" },
    { key = "event_driven_replan",    title = "Event-Driven Replan",     desc = "Skip LLM replans without new events", default = true },
    { key = "zero_token_fast_paths",  title = "Zero-Token Fast Paths",   desc = "Handle routine steps locally at $0",  default = true },
    { key = "prompt_prefix_caching",  title = "Prompt Prefix Caching",   desc = "Reuse stable prompt prefix tokens",   default = true },
    { key = "two_tier_models",        title = "Two-Tier Model Routing",  desc = "Route easy calls to a smaller model", default = true },
    { key = "allow_ownerless_autonomy", title = "Ownerless Autonomy",    desc = "Opt-in gate for zero-human world bots", default = false },
    { key = "voice_bridge",           title = "Voice Bridge Hook",       desc = "Forward events to voice bridge addon", default = false },
    { key = "companion_diary",        title = "Companion Diary",         desc = "Record structured companion journal",   default = true },
    { key = "memory_condensation",    title = "Memory Condensation",     desc = "Auto-condense older diary memories",    default = true },
    { key = "tool_calls",             title = "Validated Tool Calls",    desc = "Allow guarded companion tool actions",  default = true },
}

local RUNTIME_MODES = {
    { key = "native", label = "Native API" },
    { key = "python", label = "Python" },
    { key = "hybrid", label = "Hybrid" },
    { key = "local",  label = "Local $0" },
}

local ROUTER_MODES = {
    { key = "local_drive",     label = "local_drive" },
    { key = "openai_compat",   label = "openai_compat" },
    { key = "external_router", label = "external_router" },
}

local OPTION_DEFS = {
    { key = "daily_cap_usd",      label = "Daily Cap $ (0=unlim)", default = "0.00" },
    { key = "reserve_pct",        label = "Reserve %",             default = "10" },
    { key = "min_confidence_pct", label = "Min Confidence %",      default = "70" },
    { key = "max_bias_pct",       label = "Max Bias %",            default = "28" },
    { key = "max_reply_depth",    label = "Max Reply Depth",       default = "2" },
    { key = "max_bg_bots",        label = "Max BG Bots",           default = "60" },
    { key = "max_raid_size",      label = "Max Raid Size",         default = "20" },
    { key = "global_chat_cd_ms",  label = "Global Chat CD (ms)",   default = "22000" },
    { key = "zone_chat_cd_ms",    label = "Zone Chat CD (ms)",     default = "20000" },
    { key = "bot_public_cd_ms",   label = "Bot Public CD (ms)",    default = "300000" },
}

local API_OPTION_DEFS = {
    { key = "router_url",    label = "Router URL",         default = "http://127.0.0.1:8787" },
    { key = "token_env_var", label = "Token Env Var Name", default = "AIMMO_SIDECAR_TOKEN" },
    { key = "timeout_ms",    label = "Router Timeout (ms)", default = "450" },
}

local SUBSYSTEM_MODES = { "inherit", "native", "python", "local" }

local SUBSYSTEM_DEFS = {
    { key = "planning", label = "Planning" },
    { key = "decide",   label = "Decision Router" },
    { key = "budget",   label = "Budget Ledger" },
    { key = "breaker",  label = "Circuit Breaker" },
    { key = "chat",     label = "Chat Guard" },
    { key = "market",   label = "EWMA Market" },
    { key = "drives",   label = "Drive Engine" },
    { key = "world",    label = "World / Caps" },
    { key = "logs",     label = "Event Logs" },
    { key = "privacy",  label = "Whisper Privacy" },
}

local BEHAVIOR_OPTION_DEFS = {
    { key = "bot_reply_cooldown_ms",    label = "Bot Reply CD (ms)",     default = "40000" },
    { key = "orphan_reaper_interval_ms", label = "Reaper Interval (ms)",  default = "30000" },
    { key = "orphan_alive_timeout_ms",  label = "Alive Timeout (ms)",    default = "90000" },
    { key = "orphan_dead_timeout_ms",   label = "Dead Timeout (ms)",     default = "180000" },
    { key = "orphan_reaper_batch_size", label = "Reaper Batch Size",     default = "24" },
}

local BEHAVIOR_PRESETS = {
    {
        key = "quiet",
        label = "Quiet $0",
        cmds = {
            ".af aimmo mode local",
            ".af aimmo flag event_driven_replan on",
            ".af aimmo flag zero_token_fast_paths on",
            ".af aimmo flag two_tier_models on",
            ".af aimmo flag overnight_chat off",
        },
        note = "Local $0 mode, fast paths ON, overnight chat OFF",
    },
    {
        key = "balanced",
        label = "Balanced",
        cmds = {
            ".af aimmo mode native",
            ".af aimmo panic off",
            ".af aimmo flag chat_guard on",
            ".af aimmo flag auto_fallback on",
            ".af aimmo flag companion_diary on",
            ".af aimmo flag memory_condensation on",
            ".af aimmo flag tool_calls on",
        },
        note = "Native C++ mode, diary & safety guards ON",
    },
    {
        key = "social",
        label = "Social",
        cmds = {
            ".af aimmo mode native",
            ".af aimmo panic off",
            ".af aimmo flag chat_guard on",
            ".af aimmo flag drive_arbitration on",
            ".af aimmo flag tool_calls on",
            ".af aimmo set global_chat_cooldown_ms 10000",
            ".af aimmo set bot_reply_cooldown_ms 15000",
        },
        note = "Active chat cooldowns, drives & tool actions ON",
    },
    {
        key = "safelock",
        label = "Safe Lock",
        cmds = {
            ".af aimmo panic on",
            ".af aimmo flag tool_calls off",
            ".af aimmo flag allow_ownerless_autonomy off",
            ".af aimmo flag overnight_chat off",
        },
        note = "Paused paid LLM, tool calls & ownerless OFF",
    },
}

local TOOL_ACTION_DEFS = {
    { key = "invite_to_party",    label = "Invite Party" },
    { key = "buff_player",        label = "Buff Player" },
    { key = "challenge_duel",     label = "Duel" },
    { key = "offer_trade",        label = "Offer Trade" },
    { key = "share_quest",        label = "Share Quest" },
    { key = "hearth_to_inn",      label = "Hearth Inn" },
    { key = "set_camp",           label = "Set Camp" },
    { key = "send_mail_thank_you", label = "Mail Thanks" },
}

local LOG_FILTERS = { "All", "Decision", "Fallback", "Chat", "Budget", "Market", "System" }

local DIARY_FILTERS = { "All", "Dungeon", "Boss", "Wipe", "Quest", "Social", "Condensed" }

local GATE_DEFS = {
    { key = "cross_session_memory",   title = "Cross-Session Memory" },
    { key = "observation_callback",   title = "Observation Callback" },
    { key = "natural_language_group", title = "Natural Language Group" },
    { key = "lfg_dungeon_run",        title = "LFG Dungeon Run" },
    { key = "opposite_personas",      title = "Opposite Personas" },
}

local AUTONOMY_LEVELS = {
    { num = "0", key = "manual",          label = "0 Manual" },
    { num = "1", key = "assisted",        label = "1 Assisted" },
    { num = "2", key = "semi_autonomous", label = "2 Semi" },
    { num = "3", key = "autonomous",      label = "3 Auto" },
    { num = "4", key = "living_player",   label = "4 Living" },
}

local TAB_DEFS = {
    { key = "drives",   label = "Drives" },
    { key = "flags",    label = "Toggles" },
    { key = "options",  label = "Budget" },
    { key = "api",      label = "LLM & API" },
    { key = "behavior", label = "Behavior" },
    { key = "logs",     label = "Logs" },
    { key = "gates",    label = "Gates" },
    { key = "diary",    label = "Journal" },
    { key = "brain",    label = "Brain" },
}

local state = {
    botGuid = nil,
    botName = "None",
    status = "STANDBY",
    mode = {
        global = "native",
        planning = "native",
        decide = "native",
        budget = "native",
        breaker = "native",
        chat = "native",
        market = "native",
        drives = "native",
        world = "native",
        logs = "native",
        privacy = "native",
    },
    cfg = {
        router_mode = "local_drive",
        router_url = "http://127.0.0.1:8787",
        token_env_var = "AIMMO_SIDECAR_TOKEN",
        timeout_ms = "450",
        daily_cap_usd = "0.00",
        reserve_pct = "10",
        min_confidence_pct = "70",
        max_bias_pct = "28",
        max_reply_depth = "2",
        max_bg_bots = "60",
        max_raid_size = "20",
        global_chat_cd_ms = "22000",
        zone_chat_cd_ms = "20000",
        bot_public_cd_ms = "300000",
        bot_reply_cooldown_ms = "40000",
        orphan_reaper_interval_ms = "30000",
        orphan_alive_timeout_ms = "90000",
        orphan_dead_timeout_ms = "180000",
        orphan_reaper_batch_size = "24",
    },
    flags = {},
    drives = {
        progression = 0,
        wealth = 0,
        pvp = 0,
        pve_group = 0,
        social_guild = 0,
        chill_explore = 0,
    },
    provenance = {
        life_arc = "Unknown",
        twink_tag = "None",
        lease = "-",
        nonce = "-",
        gen = "0",
        indeterminate_lock = false,
    },
    receipts = {},
    rollup = {
        decisions = 0,
        fallbacks = 0,
        completions = 0,
        failures = 0,
        hours = {},
    },
    mind = {
        fast_hits = 0,
        replan_allowed = 0,
        replan_skipped = 0,
        prefix_cache = false,
        event_replan = true,
        fast_paths = true,
        two_tier = true,
        tools_ok = 0,
        tools_rej = 0,
    },
    ewma = {
        player_sales = 0,
        expired = 0,
        ahbot_ignored = 0,
    },
    world = {
        bg_active = 0,
        bg_cap = 0,
        raid_quota = 0,
    },
    budget = {
        spent_usd = "0.00",
        reserved_usd = "0.00",
        limit_usd = "5.00",
        calls = 0,
        denied = 0,
        tokens = 0,
        breaker = "CLOSED",
    },
    llmPaused = false,
    gates = {},
    logs = {},
    logFilter = "All",
    logPaused = false,
    diary = {},
    diaryFilter = "All",
    brain = {
        bot = "",
        autonomy = "semi_autonomous",
        mood = "neutral",
        conf = "60",
        intention = "none",
        activity = "idle",
        reason = "none",
    },
    personality = {
        courage = "0",
        curiosity = "0",
        social = "0",
        loyalty = "0",
        caution = "0",
        ambition = "0",
        discipline = "0",
        explore = "0",
        risk = "0",
    },
    needs = {
        safety = "0",
        rest = "0",
        recover = "0",
        repair = "0",
        prog = "0",
        explore = "0",
        social = "0",
    },
    ambitions = {},
    relationships = {},
    learning = {},
}

for i = 1, table.getn(FLAG_DEFS) do
    local def = FLAG_DEFS[i]
    if def.default ~= nil then
        state.flags[def.key] = def.default and true or false
    else
        state.flags[def.key] = false
    end
end
for i = 1, ROLLUP_HOURS do
    state.rollup.hours[i] = 0
end
for i = 1, table.getn(GATE_DEFS) do
    state.gates[GATE_DEFS[i].key] = { status = "PENDING", note = "" }
end

local activeTab = "drives"
local mainFrame = nil
local botText = nil
local statusPillText = nil
local tabButtons = {}
local tabPanels = {}

-- Tab 1 widgets
local arcBadgeText, twinkBadgeText, fenceText, lockBadgeText, reconcileBtn
local driveBars = {}
local drivePctTexts = {}
local receiptRows = {}
local rollupSummaryText = nil
local mindSummaryText = nil
local rollupBars = {}

-- Tab 2 widgets
local flagButtons = {}

-- Tab 3 widgets
local runtimeModeButtons = {}
local runtimeModeStatusText = nil
local routerButtons = {}
local budgetInfoText = nil
local breakerText = nil
local panicStatusText = nil
local panicBtn = nil
local marketInfoText = nil
local optionInputs = {}

-- Tab 4 widgets
local logFilterButtons = {}
local logPauseBtn = nil
local logScrollFrame = nil
local logScrollChild = nil
local logBodyText = nil

-- Tab 5 widgets
local gateRowWidgets = {}

-- Tab 6 widgets (Journal / Diary)
local diaryFilterButtons = {}
local diaryScrollFrame = nil
local diaryScrollChild = nil
local diaryBodyText = nil

-- Tab 7 widgets (LLM & API)
local apiOptionInputs = {}
local submodeButtons = {}
local apiModeStatusText = nil

-- Tab 8 widgets (Behavior & Tools)
local behaviorOptionInputs = {}
local toolNoteInput = nil
local behaviorStatusText = nil

-- Tab 9 widgets (Brain Inspector)
local brainAutonomyButtons = {}
local brainSummaryText = nil
local brainPersonalityText = nil
local brainNeedsText = nil
local brainAmbitionsText = nil
local brainRelationshipsText = nil
local brainLearningText = nil

local function Trim(s)
    if type(s) ~= "string" then return "" end
    return string.gsub(string.gsub(s, "^%s+", ""), "%s+$", "")
end

local function ToBool(v)
    if type(v) == "boolean" then return v end
    local s = string.lower(Trim(tostring(v or "")))
    return (s == "1" or s == "true" or s == "on" or s == "yes" or s == "enabled")
end

local function Clamp(val, minV, maxV)
    if val < minV then return minV end
    if val > maxV then return maxV end
    return val
end

local function NowStamp()
    if date then
        return date("%H:%M:%S")
    end
    local t = GetTime and math.floor(GetTime()) or 0
    return tostring(t) .. "s"
end

local function SendSayCmd(cmd)
    if AF_SendQuietCommand then
        AF_SendQuietCommand(cmd)
        return
    end
    if SendChatMessage then
        SendChatMessage(cmd, "SAY")
    end
end

local function FormatUnitPct(raw)
    local n = tonumber(raw)
    if not n then return nil end
    local pct = math.floor((n * 100) + 0.5)
    return tostring(pct)
end

local function ParseDrivePct(raw, fallback)
    local n = tonumber(raw)
    if not n then return fallback end
    if n >= 0 and n <= 1 then
        return n * 100
    end
    return n
end

local function EnsureSavedLogs()
    if not AzerothFriendUIDB then
        AzerothFriendUIDB = {}
    end
    if type(AzerothFriendUIDB.aimmoLogs) ~= "table" then
        AzerothFriendUIDB.aimmoLogs = {}
    end
    state.logs = AzerothFriendUIDB.aimmoLogs
end

local function AppendLog(cat, msg, tsOverride)
    EnsureSavedLogs()
    local c = Trim(tostring(cat or "System"))
    if c == "" then c = "System" end
    local entry = {
        ts = tsOverride and Trim(tostring(tsOverride)) or NowStamp(),
        cat = c,
        msg = tostring(msg or ""),
    }
    if entry.ts == "" then entry.ts = NowStamp() end
    table.insert(state.logs, entry)
    while table.getn(state.logs) > MAX_LOGS do
        table.remove(state.logs, 1)
    end
    AzerothFriendUIDB.aimmoLogs = state.logs
end

local function CategoryColor(cat)
    local c = string.lower(tostring(cat or ""))
    if c == "decision" then return COLORS.CYAN end
    if c == "fallback" then return COLORS.ORANGE end
    if c == "chat"     then return COLORS.SUCCESS end
    if c == "budget"   then return COLORS.GOLD end
    if c == "market"   then return COLORS.PURPLE end
    if c == "error" or c == "alert" then return COLORS.ALERT end
    return COLORS.LABEL
end

local function MoodColor(mood)
    local m = string.lower(Trim(tostring(mood or "")))
    if m == "triumphant" or m == "happy" or m == "excited" or m == "proud" or m == "joyful" then
        return COLORS.SUCCESS
    elseif m == "calm" or m == "curious" or m == "focused" or m == "reflective" then
        return COLORS.CYAN
    elseif m == "tense" or m == "wary" or m == "tired" or m == "cautious" then
        return COLORS.WARNING
    elseif m == "angry" or m == "grim" or m == "shaken" or m == "sad" or m == "defeated" then
        return COLORS.ALERT
    elseif m == "mystic" or m == "inspired" or m == "nostalgic" then
        return COLORS.PURPLE
    end
    return COLORS.GOLD
end

local function BotCmdArg()
    local bName = Trim(tostring(state.botName or ""))
    if bName == "" or string.lower(bName) == "none" then
        return ""
    end
    return " " .. bName
end

local function UpsertDiaryEntry(entry)
    if type(entry) ~= "table" then return end
    local id = Trim(tostring(entry.id or ""))
    if id ~= "" then
        for i = 1, table.getn(state.diary) do
            if tostring(state.diary[i].id or "") == id then
                state.diary[i] = entry
                return
            end
        end
    end
    table.insert(state.diary, 1, entry)
    while table.getn(state.diary) > MAX_DIARY do
        table.remove(state.diary)
    end
end

local function SplitLines(text)
    local lines = {}
    if type(text) ~= "string" or text == "" then
        return lines
    end
    local pos = 1
    local len = string.len(text)
    while pos <= len do
        local nl = string.find(text, "\n", pos, true)
        local seg
        if nl then
            seg = string.sub(text, pos, nl - 1)
            pos = nl + 1
        else
            seg = string.sub(text, pos)
            pos = len + 1
        end
        seg = string.gsub(seg, "\r$", "")
        if Trim(seg) ~= "" then
            table.insert(lines, seg)
        end
    end
    return lines
end

local function ParsePipeFields(line)
    local fields = {}
    if type(line) ~= "string" or line == "" then
        return fields
    end
    local pos = 1
    local len = string.len(line)
    while pos <= len do
        local sep = string.find(line, "|", pos, true)
        local seg
        if sep then
            seg = string.sub(line, pos, sep - 1)
            pos = sep + 1
        else
            seg = string.sub(line, pos)
            pos = len + 1
        end
        local eq = string.find(seg, "=", 1, true)
        if eq then
            local k = string.lower(Trim(string.sub(seg, 1, eq - 1)))
            local v = Trim(string.sub(seg, eq + 1))
            if k ~= "" then
                fields[k] = v
            end
        else
            local colon = string.find(seg, ":", 1, true)
            if colon then
                local k = string.lower(Trim(string.sub(seg, 1, colon - 1)))
                local v = Trim(string.sub(seg, colon + 1))
                if k ~= "" then
                    fields[k] = v
                end
            elseif not fields._tag and Trim(seg) ~= "" then
                fields._tag = string.upper(Trim(seg))
            end
        end
    end
    return fields
end

local function ApplySlateBackdrop(frame, isOuter)
    if not frame or not frame.SetBackdrop then return end
    if isOuter then
        frame:SetBackdrop({
            bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background",
            edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
            tile = true, tileSize = 16, edgeSize = 16,
            insets = { left = 4, right = 4, top = 4, bottom = 4 },
        })
        frame:SetBackdropColor(0.06, 0.07, 0.10, 0.88)
        frame:SetBackdropBorderColor(0.38, 0.44, 0.55, 0.90)
    else
        frame:SetBackdrop({
            bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
            edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
            tile = true, tileSize = 10, edgeSize = 10,
            insets = { left = 2, right = 2, top = 2, bottom = 2 },
        })
        frame:SetBackdropColor(0.05, 0.06, 0.09, 0.72)
        frame:SetBackdropBorderColor(0.38, 0.44, 0.55, 0.80)
    end
end

local function CreateInnerCard(parent, w, h)
    local f = CreateFrame("Frame", nil, parent)
    AF_SetSize(f, w, h)
    ApplySlateBackdrop(f, false)
    return f
end

local function RefreshHeader()
    if not mainFrame then return end
    if botText then
        local bName = (state.botName and state.botName ~= "") and state.botName or "None"
        botText:SetText(COLORS.LABEL .. "Bot: " .. COLORS.VALUE .. bName .. COLORS.RESET)
    end
    if statusPillText then
        local st = string.upper(tostring(state.status or "STANDBY"))
        local col = COLORS.MUTED
        if state.provenance.indeterminate_lock then
            st = "LOCKED"
            col = COLORS.ALERT
        elseif st == "LIVE" or st == "ACTIVE" or st == "OK" or st == "ON" or state.flags.enable then
            if st == "STANDBY" then st = "ACTIVE" end
            col = COLORS.SUCCESS
        elseif st == "DEGRADED" or st == "FALLBACK" or st == "HALF_OPEN" then
            col = COLORS.WARNING
        elseif st == "ERROR" or st == "OPEN" or st == "OFF" then
            col = COLORS.ALERT
        end
        statusPillText:SetText(col .. "[" .. st .. "]" .. COLORS.RESET)
    end
end

local function RefreshTabButtons()
    for i = 1, table.getn(TAB_DEFS) do
        local key = TAB_DEFS[i].key
        local btn = tabButtons[key]
        if btn then
            if key == activeTab then
                btn:SetText(COLORS.CYAN .. TAB_DEFS[i].label .. COLORS.RESET)
                if btn.LockHighlight then btn:LockHighlight() end
            else
                btn:SetText(TAB_DEFS[i].label)
                if btn.UnlockHighlight then btn:UnlockHighlight() end
            end
        end
        local panel = tabPanels[key]
        if panel then
            if key == activeTab then
                panel:Show()
            else
                panel:Hide()
            end
        end
    end
end

local function RefreshDrivesTab()
    if not tabPanels["drives"] then return end
    local prov = state.provenance
    if arcBadgeText then
        arcBadgeText:SetText(COLORS.LABEL .. "Life Arc: " .. COLORS.GOLD .. tostring(prov.life_arc or "Unknown") .. COLORS.RESET)
    end
    if twinkBadgeText then
        twinkBadgeText:SetText(COLORS.LABEL .. "Twink: " .. COLORS.CYAN .. tostring(prov.twink_tag or "None") .. COLORS.RESET)
    end
    if fenceText then
        fenceText:SetText(
            COLORS.LABEL .. "Lease: " .. COLORS.VALUE .. tostring(prov.lease or "-") ..
            COLORS.LABEL .. "  Nonce: " .. COLORS.VALUE .. tostring(prov.nonce or "-") ..
            COLORS.LABEL .. "  Gen: " .. COLORS.VALUE .. tostring(prov.gen or "0") .. COLORS.RESET
        )
    end
    if lockBadgeText then
        if prov.indeterminate_lock then
            lockBadgeText:SetText(COLORS.ALERT .. "Lock: INDETERMINATE" .. COLORS.RESET)
        else
            lockBadgeText:SetText(COLORS.SUCCESS .. "Lock: CLEAR" .. COLORS.RESET)
        end
    end

    for i = 1, table.getn(DRIVE_DEFS) do
        local def = DRIVE_DEFS[i]
        local pct = Clamp(tonumber(state.drives[def.key]) or 0, 0, 100)
        if driveBars[def.key] then
            driveBars[def.key]:SetValue(pct)
        end
        if drivePctTexts[def.key] then
            drivePctTexts[def.key]:SetText(string.format("%.0f%%", pct))
        end
    end

    local rCount = table.getn(state.receipts)
    for i = 1, MAX_RECEIPTS do
        local row = receiptRows[i]
        if row then
            local rec = state.receipts[i]
            if rec then
                local stCol = COLORS.VALUE
                local stU = string.upper(tostring(rec.status or ""))
                if stU == "OK" or stU == "DONE" or stU == "COMPLETED" then stCol = COLORS.SUCCESS
                elseif stU == "FALLBACK" or stU == "PENDING" or stU == "SKIP" then stCol = COLORS.WARNING
                elseif stU == "FAIL" or stU == "FAILED" or stU == "ERROR" then stCol = COLORS.ALERT
                end
                row.activity:SetText(COLORS.VALUE .. tostring(rec.activityId or "-") .. COLORS.RESET)
                row.adapter:SetText(COLORS.CYAN .. tostring(rec.adapter or "-") .. COLORS.RESET)
                row.status:SetText(stCol .. tostring(rec.status or "-") .. COLORS.RESET)
                row.gen:SetText(COLORS.MUTED .. tostring(rec.gen or "-") .. COLORS.RESET)
                row.note:SetText(COLORS.LABEL .. tostring(rec.note or "") .. COLORS.RESET)
            elseif i == 1 and rCount == 0 then
                row.activity:SetText(COLORS.MUTED .. "No receipts yet" .. COLORS.RESET)
                row.adapter:SetText("")
                row.status:SetText("")
                row.gen:SetText("")
                row.note:SetText("")
            else
                row.activity:SetText("")
                row.adapter:SetText("")
                row.status:SetText("")
                row.gen:SetText("")
                row.note:SetText("")
            end
        end
    end

    if rollupSummaryText then
        local ru = state.rollup
        rollupSummaryText:SetText(
            COLORS.LABEL .. "Decisions: " .. COLORS.VALUE .. tostring(ru.decisions or 0) ..
            COLORS.LABEL .. "    Fallbacks: " .. COLORS.ORANGE .. tostring(ru.fallbacks or 0) ..
            COLORS.LABEL .. "    Completions: " .. COLORS.SUCCESS .. tostring(ru.completions or 0) ..
            COLORS.LABEL .. "    Failures: " .. COLORS.ALERT .. tostring(ru.failures or 0) .. COLORS.RESET
        )
    end

    if mindSummaryText then
        local md = state.mind
        local pcStr = md.prefix_cache and (COLORS.SUCCESS .. "ON" .. COLORS.RESET) or (COLORS.MUTED .. "OFF" .. COLORS.RESET)
        local ttStr = md.two_tier and (COLORS.SUCCESS .. "ON" .. COLORS.RESET) or (COLORS.MUTED .. "OFF" .. COLORS.RESET)
        mindSummaryText:SetText(
            COLORS.LABEL .. "Mind:  Fast Hits: " .. COLORS.CYAN .. tostring(md.fast_hits or 0) ..
            COLORS.LABEL .. "    Replans: " .. COLORS.VALUE .. tostring(md.replan_allowed or 0) ..
            COLORS.MUTED .. "/" .. COLORS.SUCCESS .. tostring(md.replan_skipped or 0) ..
            COLORS.LABEL .. "    Tools OK/Rej: " .. COLORS.SUCCESS .. tostring(md.tools_ok or 0) ..
            COLORS.MUTED .. "/" .. COLORS.ALERT .. tostring(md.tools_rej or 0) ..
            COLORS.LABEL .. "    Prefix: " .. pcStr ..
            COLORS.LABEL .. "    Two-Tier: " .. ttStr .. COLORS.RESET
        )
    end

    local maxBin = 1
    for i = 1, ROLLUP_HOURS do
        local v = tonumber(state.rollup.hours[i]) or 0
        if v > maxBin then maxBin = v end
    end
    for i = 1, ROLLUP_HOURS do
        local tex = rollupBars[i]
        if tex then
            local v = tonumber(state.rollup.hours[i]) or 0
            local h = 2
            if v > 0 then
                h = math.max(4, math.floor((v / maxBin) * 46))
                tex:SetTexture(0.00, 0.75, 1.00, 0.85)
            else
                tex:SetTexture(0.28, 0.34, 0.44, 0.45)
            end
            tex:SetHeight(h)
        end
    end
end

local function RefreshFlagsTab()
    if not tabPanels["flags"] then return end
    for i = 1, table.getn(FLAG_DEFS) do
        local def = FLAG_DEFS[i]
        local btn = flagButtons[def.key]
        if btn then
            local isOn = state.flags[def.key] and true or false
            if isOn then
                btn:SetText(COLORS.SUCCESS .. "ON" .. COLORS.RESET)
            else
                btn:SetText(COLORS.ALERT .. "OFF" .. COLORS.RESET)
            end
        end
    end
end

local function RefreshOptionsTab()
    if not tabPanels["options"] then return end
    local curRuntime = string.lower(tostring(state.mode.global or "native"))
    for i = 1, table.getn(RUNTIME_MODES) do
        local rDef = RUNTIME_MODES[i]
        local btn = runtimeModeButtons[rDef.key]
        if btn then
            if rDef.key == curRuntime then
                btn:SetText(COLORS.CYAN .. "[" .. rDef.label .. "]" .. COLORS.RESET)
                if btn.LockHighlight then btn:LockHighlight() end
            else
                btn:SetText(rDef.label)
                if btn.UnlockHighlight then btn:UnlockHighlight() end
            end
        end
    end

    if runtimeModeStatusText then
        local m = state.mode
        runtimeModeStatusText:SetText(
            COLORS.LABEL .. "Effective: " ..
            COLORS.VALUE .. "plan=" .. tostring(m.planning or "native") ..
            "  dec=" .. tostring(m.decide or "native") ..
            "  bud=" .. tostring(m.budget or "native") ..
            "  brk=" .. tostring(m.breaker or "native") ..
            "  chat=" .. tostring(m.chat or "native") ..
            "  mkt=" .. tostring(m.market or "native") ..
            "  drv=" .. tostring(m.drives or "native") ..
            "  wld=" .. tostring(m.world or "native") ..
            "  log=" .. tostring(m.logs or "native") ..
            "  prv=" .. tostring(m.privacy or "native") .. COLORS.RESET
        )
    end

    local curMode = string.lower(tostring(state.cfg.router_mode or "local_drive"))
    for i = 1, table.getn(ROUTER_MODES) do
        local m = ROUTER_MODES[i].key
        local btn = routerButtons[m]
        if btn then
            if m == curMode then
                btn:SetText(COLORS.CYAN .. "[" .. m .. "]" .. COLORS.RESET)
                if btn.LockHighlight then btn:LockHighlight() end
            else
                btn:SetText(m)
                if btn.UnlockHighlight then btn:UnlockHighlight() end
            end
        end
    end

    if budgetInfoText then
        local b = state.budget
        budgetInfoText:SetText(
            COLORS.LABEL .. "Spent / Reserved / Limit: " ..
            COLORS.VALUE .. "$" .. tostring(b.spent_usd or "0.00") ..
            COLORS.MUTED .. " / " ..
            COLORS.WARNING .. "$" .. tostring(b.reserved_usd or "0.00") ..
            COLORS.MUTED .. " / " ..
            COLORS.GOLD .. "$" .. tostring(b.limit_usd or "5.00") .. "\n" ..
            COLORS.LABEL .. "Calls: " .. COLORS.VALUE .. tostring(b.calls or 0) ..
            COLORS.LABEL .. "   Denied: " .. COLORS.ALERT .. tostring(b.denied or 0) ..
            COLORS.LABEL .. "   Tokens: " .. COLORS.CYAN .. tostring(b.tokens or 0) .. COLORS.RESET
        )
    end

    if breakerText then
        local br = string.upper(tostring(state.budget.breaker or "CLOSED"))
        local col = COLORS.SUCCESS
        if br == "OPEN" then col = COLORS.ALERT
        elseif br == "HALF_OPEN" then col = COLORS.WARNING
        end
        breakerText:SetText(COLORS.LABEL .. "Circuit Breaker: " .. col .. br .. COLORS.RESET)
    end

    if panicStatusText then
        if state.llmPaused then
            panicStatusText:SetText(COLORS.LABEL .. "Paid LLM: " .. COLORS.ALERT .. "PAUSED (PANIC)" .. COLORS.RESET)
        else
            panicStatusText:SetText(COLORS.LABEL .. "Paid LLM: " .. COLORS.SUCCESS .. "RUNNING" .. COLORS.RESET)
        end
    end

    if panicBtn then
        if state.llmPaused then
            panicBtn:SetText(COLORS.ALERT .. "RESUME LLM" .. COLORS.RESET)
        else
            panicBtn:SetText(COLORS.SUCCESS .. "PAUSE PAID LLM" .. COLORS.RESET)
        end
    end

    if marketInfoText then
        local e = state.ewma
        local w = state.world
        local lines = {}
        if e.items ~= nil then
            table.insert(lines, COLORS.LABEL .. "Tracked Items: " .. COLORS.SUCCESS .. tostring(e.items) .. COLORS.RESET)
            table.insert(lines, COLORS.LABEL .. "Mean Abs Bias: " .. COLORS.ORANGE .. tostring(e.mean_abs_bias or "0.000") .. COLORS.RESET)
            table.insert(lines, COLORS.LABEL .. "Alpha / Rev / Clamp: " .. COLORS.MUTED .. tostring(e.alpha or "-") .. " / " .. tostring(e.reversion or "-") .. " / " .. tostring(e.clamp or "-") .. COLORS.RESET)
        else
            table.insert(lines, COLORS.LABEL .. "Player Sales: " .. COLORS.SUCCESS .. tostring(e.player_sales or 0) .. COLORS.RESET)
            table.insert(lines, COLORS.LABEL .. "Expired: " .. COLORS.ORANGE .. tostring(e.expired or 0) .. COLORS.RESET)
            table.insert(lines, COLORS.LABEL .. "AHBot Ignored: " .. COLORS.MUTED .. tostring(e.ahbot_ignored or 0) .. COLORS.RESET)
        end
        table.insert(lines, COLORS.LABEL .. "BG Active / Cap: " .. COLORS.VALUE .. tostring(w.bg_active or 0) .. " / " .. tostring(w.bg_cap or 0) .. COLORS.RESET)
        table.insert(lines, COLORS.LABEL .. "Raid Quota: " .. COLORS.CYAN .. tostring(w.raid_quota or 0) .. COLORS.RESET)
        marketInfoText:SetText(table.concat(lines, "\n"))
    end

    for i = 1, table.getn(OPTION_DEFS) do
        local def = OPTION_DEFS[i]
        local eb = optionInputs[def.key]
        if eb and not AF_HasFocus(eb) then
            eb:SetText(tostring(state.cfg[def.key] or def.default or ""))
        end
    end
end

local function RefreshLogsTab()
    if not tabPanels["logs"] then return end
    for i = 1, table.getn(LOG_FILTERS) do
        local fName = LOG_FILTERS[i]
        local btn = logFilterButtons[fName]
        if btn then
            if state.logFilter == fName then
                btn:SetText(COLORS.CYAN .. fName .. COLORS.RESET)
                if btn.LockHighlight then btn:LockHighlight() end
            else
                btn:SetText(fName)
                if btn.UnlockHighlight then btn:UnlockHighlight() end
            end
        end
    end
    if logPauseBtn then
        logPauseBtn:SetText(state.logPaused and (COLORS.WARNING .. "Resume" .. COLORS.RESET) or "Pause")
    end

    if not logBodyText or not logScrollChild or not logScrollFrame then return end
    EnsureSavedLogs()
    local lines = {}
    local fLower = string.lower(tostring(state.logFilter or "All"))
    for i = 1, table.getn(state.logs) do
        local e = state.logs[i]
        local cLower = string.lower(tostring(e.cat or "system"))
        if fLower == "all" or fLower == cLower then
            local col = CategoryColor(e.cat)
            table.insert(lines,
                COLORS.MUTED .. "[" .. tostring(e.ts or "--:--:--") .. "] " ..
                col .. "[" .. string.upper(tostring(e.cat or "SYS")) .. "] " ..
                COLORS.VALUE .. tostring(e.msg or "") .. COLORS.RESET
            )
        end
    end

    local text
    if table.getn(lines) == 0 then
        text = COLORS.MUTED .. "No matching log entries." .. COLORS.RESET
    else
        text = table.concat(lines, "\n")
    end
    logBodyText:SetText(text)
    local h = AF_EstimateTextHeight(text, 660, 280)
    logScrollChild:SetHeight(h)
    AF_SyncScrollFrame(logScrollFrame, false)
end

local function RefreshGatesTab()
    if not tabPanels["gates"] then return end
    for i = 1, table.getn(GATE_DEFS) do
        local def = GATE_DEFS[i]
        local w = gateRowWidgets[def.key]
        local g = state.gates[def.key] or { status = "PENDING", note = "" }
        if w then
            local stU = string.upper(tostring(g.status or "PENDING"))
            local col = COLORS.WARNING
            if stU == "PASSED" or stU == "PASS" then
                stU = "PASSED"
                col = COLORS.SUCCESS
            elseif stU == "FAILED" or stU == "FAIL" then
                stU = "FAILED"
                col = COLORS.ALERT
            else
                stU = "PENDING"
            end
            w.badge:SetText(col .. "[" .. stU .. "]" .. COLORS.RESET)
            local noteStr = Trim(tostring(g.note or ""))
            if noteStr == "" then noteStr = "No note recorded." end
            w.note:SetText(COLORS.MUTED .. noteStr .. COLORS.RESET)
        end
    end
end

local function RefreshDiaryTab()
    if not tabPanels["diary"] then return end
    for i = 1, table.getn(DIARY_FILTERS) do
        local fName = DIARY_FILTERS[i]
        local btn = diaryFilterButtons[fName]
        if btn then
            if state.diaryFilter == fName then
                btn:SetText(COLORS.CYAN .. fName .. COLORS.RESET)
                if btn.LockHighlight then btn:LockHighlight() end
            else
                btn:SetText(fName)
                if btn.UnlockHighlight then btn:UnlockHighlight() end
            end
        end
    end

    if not diaryBodyText or not diaryScrollChild or not diaryScrollFrame then return end
    local lines = {}
    local fLower = string.lower(tostring(state.diaryFilter or "All"))
    for i = 1, table.getn(state.diary) do
        local e = state.diary[i]
        local tLower = string.lower(tostring(e.entryType or "general"))
        local tagsLower = string.lower(tostring(e.tags or ""))
        local match = (fLower == "all")
        if not match then
            if fLower == "condensed" then
                match = (tLower == "condensed" or string.find(tagsLower, "condensed", 1, true) ~= nil)
            else
                match = (tLower == fLower or string.find(tagsLower, fLower, 1, true) ~= nil)
            end
        end
        if match then
            local moodName = Trim(tostring(e.mood or "neutral"))
            if moodName == "" then moodName = "neutral" end
            local mCol = MoodColor(moodName)
            local imp = Clamp(tonumber(e.imp) or 1, 1, 5)
            local typeTag = string.upper(Trim(tostring(e.entryType or "ENTRY")))
            if typeTag == "" then typeTag = "ENTRY" end
            local titleStr = Trim(tostring(e.title or "Untitled"))
            if titleStr == "" then titleStr = "Untitled" end
            local bodyStr = Trim(tostring(e.body or ""))
            local zoneStr = Trim(tostring(e.zone or ""))
            local meta = ""
            if zoneStr ~= "" then
                meta = COLORS.MUTED .. "  [" .. zoneStr .. "]" .. COLORS.RESET
            end
            if Trim(tostring(e.tags or "")) ~= "" then
                meta = meta .. COLORS.MUTED .. "  #" .. tostring(e.tags) .. COLORS.RESET
            end
            local header = mCol .. "[" .. string.upper(moodName) .. "]" .. COLORS.RESET ..
                " " .. COLORS.CYAN .. "[" .. typeTag .. "]" .. COLORS.RESET ..
                " " .. COLORS.GOLD .. "[IMP " .. tostring(imp) .. "/5]" .. COLORS.RESET ..
                " " .. COLORS.VALUE .. titleStr .. COLORS.RESET .. meta
            table.insert(lines, header)
            if bodyStr ~= "" then
                table.insert(lines, "  " .. COLORS.LABEL .. bodyStr .. COLORS.RESET)
            end
            table.insert(lines, " ")
        end
    end

    local text
    if table.getn(lines) == 0 then
        text = COLORS.MUTED .. "No matching journal entries yet. Click Refresh or Condense Now." .. COLORS.RESET
    else
        text = table.concat(lines, "\n")
    end
    diaryBodyText:SetText(text)
    local h = AF_EstimateTextHeight(text, 660, 280)
    diaryScrollChild:SetHeight(h)
    AF_SyncScrollFrame(diaryScrollFrame, false)
end

local function RefreshApiTab()
    if not tabPanels["api"] then return end
    for i = 1, table.getn(API_OPTION_DEFS) do
        local def = API_OPTION_DEFS[i]
        local eb = apiOptionInputs[def.key]
        if eb and not AF_HasFocus(eb) then
            eb:SetText(tostring(state.cfg[def.key] or def.default or ""))
        end
    end
    for i = 1, table.getn(SUBSYSTEM_DEFS) do
        local sKey = SUBSYSTEM_DEFS[i].key
        local cur = string.lower(tostring(state.mode[sKey] or "inherit"))
        local rowBtns = submodeButtons[sKey]
        if rowBtns then
            for j = 1, table.getn(SUBSYSTEM_MODES) do
                local mKey = SUBSYSTEM_MODES[j]
                local btn = rowBtns[mKey]
                if btn then
                    if cur == mKey then
                        btn:SetText(COLORS.CYAN .. string.upper(mKey) .. COLORS.RESET)
                        if btn.LockHighlight then btn:LockHighlight() end
                    else
                        btn:SetText(mKey)
                        if btn.UnlockHighlight then btn:UnlockHighlight() end
                    end
                end
            end
        end
    end
    if apiModeStatusText then
        apiModeStatusText:SetText(
            COLORS.LABEL .. "Global Exec Mode: " .. COLORS.CYAN .. string.upper(tostring(state.mode.global or "native")) ..
            COLORS.LABEL .. "  |  Router: " .. COLORS.VALUE .. tostring(state.cfg.router_mode or "local_drive") ..
            COLORS.MUTED .. "  (Raw API keys are NEVER sent over addon chat)" .. COLORS.RESET
        )
    end
end

local function RefreshBehaviorTab()
    if not tabPanels["behavior"] then return end
    for i = 1, table.getn(BEHAVIOR_OPTION_DEFS) do
        local def = BEHAVIOR_OPTION_DEFS[i]
        local eb = behaviorOptionInputs[def.key]
        if eb and not AF_HasFocus(eb) then
            eb:SetText(tostring(state.cfg[def.key] or def.default or ""))
        end
    end
    if behaviorStatusText then
        behaviorStatusText:SetText(
            COLORS.LABEL .. "Active Bot: " .. COLORS.VALUE .. tostring(state.botName or "None") ..
            COLORS.LABEL .. "  |  Tools OK/Rej: " .. COLORS.SUCCESS .. tostring(state.mind and state.mind.tools_ok or 0) ..
            COLORS.LABEL .. " / " .. COLORS.ALERT .. tostring(state.mind and state.mind.tools_rej or 0) .. COLORS.RESET
        )
    end
end

local function RefreshBrainTab()
    if not tabPanels["brain"] then return end
    local curAuto = string.lower(tostring(state.brain.autonomy or "semi_autonomous"))
    for i = 1, table.getn(AUTONOMY_LEVELS) do
        local aDef = AUTONOMY_LEVELS[i]
        local btn = brainAutonomyButtons[aDef.num]
        if btn then
            if curAuto == aDef.key then
                btn:SetText(COLORS.CYAN .. "[" .. aDef.label .. "]" .. COLORS.RESET)
                if btn.LockHighlight then btn:LockHighlight() end
            else
                btn:SetText(aDef.label)
                if btn.UnlockHighlight then btn:UnlockHighlight() end
            end
        end
    end

    if brainSummaryText then
        local br = state.brain
        local moodCol = MoodColor(br.mood)
        brainSummaryText:SetText(
            COLORS.LABEL .. "Autonomy: " .. COLORS.CYAN .. tostring(br.autonomy or "semi_autonomous") ..
            COLORS.LABEL .. "    Mood: " .. moodCol .. tostring(br.mood or "neutral") ..
            COLORS.LABEL .. "    Confidence: " .. COLORS.GOLD .. tostring(br.conf or "0") .. "%\n" ..
            COLORS.LABEL .. "Current Intention: " .. COLORS.VALUE .. tostring(br.intention or "none") ..
            COLORS.LABEL .. "    Last Activity: " .. COLORS.VALUE .. tostring(br.activity or "idle") .. "\n" ..
            COLORS.LABEL .. "Decision Reason: " .. COLORS.MUTED .. tostring(br.reason or "none") .. COLORS.RESET
        )
    end

    if brainPersonalityText then
        local p = state.personality
        brainPersonalityText:SetText(
            COLORS.LABEL .. "Courage: " .. COLORS.VALUE .. tostring(p.courage or "0") .. "%" ..
            COLORS.LABEL .. "   Curiosity: " .. COLORS.VALUE .. tostring(p.curiosity or "0") .. "%" ..
            COLORS.LABEL .. "   Social: " .. COLORS.VALUE .. tostring(p.social or "0") .. "%\n" ..
            COLORS.LABEL .. "Loyalty: " .. COLORS.VALUE .. tostring(p.loyalty or "0") .. "%" ..
            COLORS.LABEL .. "   Caution: " .. COLORS.VALUE .. tostring(p.caution or "0") .. "%" ..
            COLORS.LABEL .. "   Ambition: " .. COLORS.VALUE .. tostring(p.ambition or "0") .. "%\n" ..
            COLORS.LABEL .. "Discipline: " .. COLORS.VALUE .. tostring(p.discipline or "0") .. "%" ..
            COLORS.LABEL .. "   Explore: " .. COLORS.VALUE .. tostring(p.explore or "0") .. "%" ..
            COLORS.LABEL .. "   Risk: " .. COLORS.VALUE .. tostring(p.risk or "0") .. "%" .. COLORS.RESET
        )
    end

    if brainNeedsText then
        local n = state.needs
        brainNeedsText:SetText(
            COLORS.LABEL .. "Safety: " .. COLORS.VALUE .. tostring(n.safety or "0") .. "%" ..
            COLORS.LABEL .. "    Rest: " .. COLORS.VALUE .. tostring(n.rest or "0") .. "%\n" ..
            COLORS.LABEL .. "Recover: " .. COLORS.VALUE .. tostring(n.recover or "0") .. "%" ..
            COLORS.LABEL .. "    Repair: " .. COLORS.VALUE .. tostring(n.repair or "0") .. "%\n" ..
            COLORS.LABEL .. "Prog: " .. COLORS.VALUE .. tostring(n.prog or "0") .. "%" ..
            COLORS.LABEL .. "    Explore: " .. COLORS.VALUE .. tostring(n.explore or "0") .. "%\n" ..
            COLORS.LABEL .. "Social: " .. COLORS.VALUE .. tostring(n.social or "0") .. "%" .. COLORS.RESET
        )
    end

    if brainAmbitionsText then
        local aCount = table.getn(state.ambitions)
        if aCount == 0 then
            brainAmbitionsText:SetText(COLORS.MUTED .. "No active or suspended ambitions." .. COLORS.RESET)
        else
            local lines = {}
            for i = 1, aCount do
                local a = state.ambitions[i]
                local stU = string.upper(tostring(a.status or "ACTIVE"))
                local stCol = (stU == "ACTIVE") and COLORS.SUCCESS or COLORS.WARNING
                table.insert(lines,
                    stCol .. "[" .. stU .. "] " .. COLORS.VALUE .. tostring(a.title or a.goalType or "-") .. "\n" ..
                    COLORS.MUTED .. "  " .. tostring(a.horizon or "-") ..
                    "  p=" .. tostring(a.prio or "0") ..
                    "  " .. tostring(a.pct or "0") .. "%" .. COLORS.RESET
                )
            end
            brainAmbitionsText:SetText(table.concat(lines, "\n"))
        end
    end

    if brainRelationshipsText then
        local rCount = table.getn(state.relationships)
        if rCount == 0 then
            brainRelationshipsText:SetText(COLORS.MUTED .. "No relationships recorded." .. COLORS.RESET)
        else
            local lines = {}
            for i = 1, rCount do
                local r = state.relationships[i]
                table.insert(lines,
                    COLORS.CYAN .. tostring(r.peer or "-") ..
                    COLORS.MUTED .. " (" .. tostring(r.kind or "player") .. ")\n" ..
                    COLORS.LABEL .. "  fam=" .. COLORS.VALUE .. tostring(r.fam or "0") .. "%" ..
                    COLORS.LABEL .. " tr=" .. COLORS.VALUE .. tostring(r.trust or "0") .. "%" ..
                    COLORS.LABEL .. " fr=" .. COLORS.VALUE .. tostring(r.friend or "0") .. "%" ..
                    COLORS.MUTED .. " sh=" .. tostring(r.shared or "0") .. COLORS.RESET
                )
            end
            brainRelationshipsText:SetText(table.concat(lines, "\n"))
        end
    end

    if brainLearningText then
        local lCount = table.getn(state.learning)
        if lCount == 0 then
            brainLearningText:SetText(COLORS.MUTED .. "No tactical learning entries." .. COLORS.RESET)
        else
            local lines = {}
            for i = 1, lCount do
                local lx = state.learning[i]
                local cdStr = (tostring(lx.cd or "0") == "1") and (COLORS.ALERT .. " [CD]" .. COLORS.RESET) or ""
                table.insert(lines,
                    COLORS.VALUE .. tostring(lx.ctx or "-") .. cdStr .. "\n" ..
                    COLORS.SUCCESS .. "  ok=" .. tostring(lx.ok or "0") ..
                    COLORS.ALERT .. " fail=" .. tostring(lx.fail or "0") ..
                    COLORS.GOLD .. " conf=" .. tostring(lx.conf or "0") .. "%" .. COLORS.RESET
                )
            end
            brainLearningText:SetText(table.concat(lines, "\n"))
        end
    end
end

local function RefreshAllUI()
    if not mainFrame or not mainFrame:IsShown() then return end
    RefreshHeader()
    RefreshTabButtons()
    if activeTab == "drives" then
        RefreshDrivesTab()
    elseif activeTab == "flags" then
        RefreshFlagsTab()
    elseif activeTab == "options" then
        RefreshOptionsTab()
    elseif activeTab == "api" then
        RefreshApiTab()
    elseif activeTab == "behavior" then
        RefreshBehaviorTab()
    elseif activeTab == "logs" then
        RefreshLogsTab()
    elseif activeTab == "gates" then
        RefreshGatesTab()
    elseif activeTab == "diary" then
        RefreshDiaryTab()
    elseif activeTab == "brain" then
        RefreshBrainTab()
    end
end

local function ParseAimmoPayload(body)
    local lines = SplitLines(body)
    local sawLog = false
    for i = 1, table.getn(lines) do
        local line = lines[i]
        local f = ParsePipeFields(line)
        local tag = f._tag or ""

        if tag == "CFG" then
            if f.router_mode or f.router or f.mode then state.cfg.router_mode = f.router_mode or f.router or f.mode end
            if f.url then state.cfg.router_url = f.url end
            if f.token_env then state.cfg.token_env_var = f.token_env end
            if f.daily_budget then state.cfg.daily_cap_usd = f.daily_budget end
            if f.reserve then
                local rPct = FormatUnitPct(f.reserve)
                if rPct then state.cfg.reserve_pct = rPct end
            end
            if f.min_conf then
                local cPct = FormatUnitPct(f.min_conf)
                if cPct then state.cfg.min_confidence_pct = cPct end
            end
            if f.reply_depth then state.cfg.max_reply_depth = f.reply_depth end
            if f.bg_cap then state.cfg.max_bg_bots = f.bg_cap end
            if f.raid_size then state.cfg.max_raid_size = f.raid_size end
            if f.chat_global_ms then state.cfg.global_chat_cd_ms = f.chat_global_ms end
            if f.chat_zone_ms then state.cfg.zone_chat_cd_ms = f.chat_zone_ms end
            if f.chat_pub_ms then state.cfg.bot_public_cd_ms = f.chat_pub_ms end
            if f.chat_reply_ms then state.cfg.bot_reply_cooldown_ms = f.chat_reply_ms end
            if f.reaper_int_ms then state.cfg.orphan_reaper_interval_ms = f.reaper_int_ms end
            if f.reaper_alive_ms then state.cfg.orphan_alive_timeout_ms = f.reaper_alive_ms end
            if f.reaper_dead_ms then state.cfg.orphan_dead_timeout_ms = f.reaper_dead_ms end
            if f.reaper_batch then state.cfg.orphan_reaper_batch_size = f.reaper_batch end
            if f.status then state.status = f.status end
            for j = 1, table.getn(OPTION_DEFS) do
                local k = OPTION_DEFS[j].key
                if f[k] ~= nil then state.cfg[k] = f[k] end
            end
            for j = 1, table.getn(API_OPTION_DEFS) do
                local k = API_OPTION_DEFS[j].key
                if f[k] ~= nil then state.cfg[k] = f[k] end
            end
            for j = 1, table.getn(BEHAVIOR_OPTION_DEFS) do
                local k = BEHAVIOR_OPTION_DEFS[j].key
                if f[k] ~= nil then state.cfg[k] = f[k] end
            end
        elseif tag == "MODE" then
            if f.global then state.mode.global = string.lower(f.global) end
            if f.planning then state.mode.planning = string.lower(f.planning) end
            if f.decide then state.mode.decide = string.lower(f.decide) end
            if f.budget then state.mode.budget = string.lower(f.budget) end
            if f.breaker then state.mode.breaker = string.lower(f.breaker) end
            if f.chat then state.mode.chat = string.lower(f.chat) end
            if f.market then state.mode.market = string.lower(f.market) end
            if f.drives then state.mode.drives = string.lower(f.drives) end
            if f.world then state.mode.world = string.lower(f.world) end
            if f.logs then state.mode.logs = string.lower(f.logs) end
            if f.privacy then state.mode.privacy = string.lower(f.privacy) end
        elseif tag == "FLAGS" then
            for j = 1, table.getn(FLAG_DEFS) do
                local k = FLAG_DEFS[j].key
                if f[k] ~= nil then
                    state.flags[k] = ToBool(f[k])
                end
            end
        elseif tag == "DRIVES" then
            local pVal = f.progression ~= nil and f.progression or f.prog
            if pVal ~= nil then state.drives.progression = ParseDrivePct(pVal, state.drives.progression) end
            if f.wealth ~= nil then state.drives.wealth = ParseDrivePct(f.wealth, state.drives.wealth) end
            if f.pvp ~= nil then state.drives.pvp = ParseDrivePct(f.pvp, state.drives.pvp) end
            local pveVal = f.pve_group ~= nil and f.pve_group or f.pve
            if pveVal ~= nil then state.drives.pve_group = ParseDrivePct(pveVal, state.drives.pve_group) end
            local socVal = f.social_guild ~= nil and f.social_guild or f.social
            if socVal ~= nil then state.drives.social_guild = ParseDrivePct(socVal, state.drives.social_guild) end
            local chillVal = f.chill_explore ~= nil and f.chill_explore or f.chill
            if chillVal ~= nil then state.drives.chill_explore = ParseDrivePct(chillVal, state.drives.chill_explore) end
            if f.life_arc or f.arc then state.provenance.life_arc = f.life_arc or f.arc end
            if f.twink_tag or f.twink then state.provenance.twink_tag = f.twink_tag or f.twink end
        elseif tag == "PROVENANCE" then
            if f.life_arc or f.arc then state.provenance.life_arc = f.life_arc or f.arc end
            if f.twink_tag or f.twink then state.provenance.twink_tag = f.twink_tag or f.twink end
            if f.lease or f.active_lease or f.permit_ring then state.provenance.lease = f.lease or f.active_lease or f.permit_ring end
            if f.nonce or f.boot_nonce or f.boot then state.provenance.nonce = f.nonce or f.boot_nonce or f.boot end
            if f.gen then state.provenance.gen = f.gen end
            if f.indeterminate_lock ~= nil or f.lock ~= nil then
                state.provenance.indeterminate_lock = ToBool(f.indeterminate_lock ~= nil and f.indeterminate_lock or f.lock)
            elseif f.indeterminate ~= nil then
                state.provenance.indeterminate_lock = ((tonumber(f.indeterminate) or 0) > 0)
            end
        elseif tag == "RECEIPT" then
            local actId = f.activityid or f.activity or f.id or f.last_act or "-"
            local adp = f.adapter or "-"
            if not (actId == "0" and adp == "none") then
                local isIndet = ToBool(f.indet)
                local recStatus = f.status
                if not recStatus then
                    if isIndet then
                        recStatus = "INDET"
                    elseif f.ok ~= nil then
                        recStatus = ToBool(f.ok) and "OK" or "FAIL"
                    else
                        recStatus = "-"
                    end
                end
                local rec = {
                    activityId = actId,
                    adapter = adp,
                    status = recStatus,
                    gen = f.gen or "-",
                    note = f.note or "",
                    indeterminate = isIndet,
                }
                table.insert(state.receipts, 1, rec)
                while table.getn(state.receipts) > MAX_RECEIPTS do
                    table.remove(state.receipts)
                end
            end
        elseif tag == "EWMA" then
            if f.items ~= nil then state.ewma.items = tonumber(f.items) or state.ewma.items end
            if f.mean_abs_bias ~= nil then state.ewma.mean_abs_bias = f.mean_abs_bias end
            if f.alpha ~= nil then state.ewma.alpha = f.alpha end
            if f.reversion ~= nil then state.ewma.reversion = f.reversion end
            if f.clamp ~= nil then state.ewma.clamp = f.clamp end
            if f.player_sales or f.sales then state.ewma.player_sales = tonumber(f.player_sales or f.sales) or state.ewma.player_sales end
            if f.expired then state.ewma.expired = tonumber(f.expired) or state.ewma.expired end
            if f.ahbot_ignored or f.ignored then state.ewma.ahbot_ignored = tonumber(f.ahbot_ignored or f.ignored) or state.ewma.ahbot_ignored end
        elseif tag == "BUDGET" then
            if f.spent_usd or f.spent then state.budget.spent_usd = f.spent_usd or f.spent end
            if f.reserved_usd or f.reserved then state.budget.reserved_usd = f.reserved_usd or f.reserved end
            if f.limit_usd or f.limit then state.budget.limit_usd = f.limit_usd or f.limit end
            if f.calls then state.budget.calls = tonumber(f.calls) or state.budget.calls end
            if f.denied then state.budget.denied = tonumber(f.denied) or state.budget.denied end
            if f.tokens then state.budget.tokens = tonumber(f.tokens) or state.budget.tokens end
            if f.breaker then
                state.budget.breaker = string.upper(f.breaker)
            elseif f.breaker_open ~= nil then
                state.budget.breaker = ToBool(f.breaker_open) and "OPEN" or "CLOSED"
            end
            if f.llm_paused ~= nil then
                state.llmPaused = ToBool(f.llm_paused)
            elseif f.paused ~= nil then
                state.llmPaused = ToBool(f.paused)
            end
        elseif tag == "ROLLUP" then
            if f.decisions then state.rollup.decisions = tonumber(f.decisions) or state.rollup.decisions end
            if f.fallbacks then state.rollup.fallbacks = tonumber(f.fallbacks) or state.rollup.fallbacks end
            if f.completions then state.rollup.completions = tonumber(f.completions) or state.rollup.completions end
            if f.failures then state.rollup.failures = tonumber(f.failures) or state.rollup.failures end
            local bins = f.hours or f.bins
            if bins and bins ~= "" then
                local idx = 1
                for numStr in string.gfind(bins, "([^,]+)") do
                    if idx <= ROLLUP_HOURS then
                        state.rollup.hours[idx] = tonumber(numStr) or 0
                        idx = idx + 1
                    end
                end
            end
        elseif tag == "MIND" then
            if f.fast_hits ~= nil then state.mind.fast_hits = tonumber(f.fast_hits) or state.mind.fast_hits end
            if f.replan_allowed ~= nil then state.mind.replan_allowed = tonumber(f.replan_allowed) or state.mind.replan_allowed end
            if f.replan_skipped ~= nil then state.mind.replan_skipped = tonumber(f.replan_skipped) or state.mind.replan_skipped end
            if f.prefix_cache ~= nil then state.mind.prefix_cache = ToBool(f.prefix_cache) end
            if f.event_replan ~= nil then state.mind.event_replan = ToBool(f.event_replan) end
            if f.fast_paths ~= nil then state.mind.fast_paths = ToBool(f.fast_paths) end
            if f.two_tier ~= nil then state.mind.two_tier = ToBool(f.two_tier) end
            if f.llm_paused ~= nil then state.llmPaused = ToBool(f.llm_paused) end
            if f.tools_ok ~= nil then state.mind.tools_ok = tonumber(f.tools_ok) or state.mind.tools_ok end
            if f.tools_rej ~= nil then state.mind.tools_rej = tonumber(f.tools_rej) or state.mind.tools_rej end
        elseif tag == "DIARY" then
            local entry = {
                id = f.id or "",
                entryType = f["type"] or "entry",
                mood = f.mood or "neutral",
                imp = Clamp(tonumber(f.imp) or 1, 1, 5),
                zone = f.zone or "",
                tags = f.tags or "",
                title = f.title or "Untitled",
                body = f.body or "",
            }
            UpsertDiaryEntry(entry)
        elseif tag == "WORLD" then
            if f.bg_active ~= nil then state.world.bg_active = tonumber(f.bg_active) or state.world.bg_active end
            if f.bg_cap ~= nil then state.world.bg_cap = tonumber(f.bg_cap) or state.world.bg_cap end
            if f.raid_quota ~= nil then
                state.world.raid_quota = tonumber(f.raid_quota) or state.world.raid_quota
            elseif f.raid_size ~= nil then
                state.world.raid_quota = tonumber(f.raid_size) or state.world.raid_quota
            end
            if f.dungeon_occupants ~= nil then state.world.dungeon_occupants = tonumber(f.dungeon_occupants) or state.world.dungeon_occupants end
            if f.orphans_evacuated ~= nil then state.world.orphans_evacuated = tonumber(f.orphans_evacuated) or state.world.orphans_evacuated end
        elseif tag == "GATES" then
            if f.name and state.gates[f.name] then
                if f.status then state.gates[f.name].status = string.upper(f.status) end
                if f.note ~= nil then state.gates[f.name].note = f.note end
            else
                for j = 1, table.getn(GATE_DEFS) do
                    local gk = GATE_DEFS[j].key
                    if f[gk] ~= nil then
                        state.gates[gk].status = string.upper(f[gk])
                    end
                    local nk = gk .. "_note"
                    if f[nk] ~= nil then
                        state.gates[gk].note = f[nk]
                    end
                end
            end
        elseif tag == "BRAIN" then
            if f.bot ~= nil then state.brain.bot = f.bot end
            if f.autonomy ~= nil then state.brain.autonomy = string.lower(f.autonomy) end
            if f.mood ~= nil then state.brain.mood = f.mood end
            if f.conf ~= nil then state.brain.conf = f.conf end
            if f.intention ~= nil then state.brain.intention = f.intention end
            if f.activity ~= nil then state.brain.activity = f.activity end
            if f.reason ~= nil then state.brain.reason = f.reason end
            state.ambitions = {}
            state.relationships = {}
            state.learning = {}
        elseif tag == "PERS" then
            if f.courage ~= nil then state.personality.courage = f.courage end
            if f.curiosity ~= nil then state.personality.curiosity = f.curiosity end
            if f.social ~= nil then state.personality.social = f.social end
            if f.loyalty ~= nil then state.personality.loyalty = f.loyalty end
            if f.caution ~= nil then state.personality.caution = f.caution end
            if f.ambition ~= nil then state.personality.ambition = f.ambition end
            if f.discipline ~= nil then state.personality.discipline = f.discipline end
            if f.explore ~= nil then state.personality.explore = f.explore end
            if f.risk ~= nil then state.personality.risk = f.risk end
        elseif tag == "NEEDS" then
            if f.safety ~= nil then state.needs.safety = f.safety end
            if f.rest ~= nil then state.needs.rest = f.rest end
            if f.recover ~= nil then state.needs.recover = f.recover end
            if f.repair ~= nil then state.needs.repair = f.repair end
            if f.prog ~= nil then state.needs.prog = f.prog end
            if f.explore ~= nil then state.needs.explore = f.explore end
            if f.social ~= nil then state.needs.social = f.social end
        elseif tag == "AMB" then
            table.insert(state.ambitions, {
                id = f.id or "",
                horizon = f.horizon or "",
                goalType = f["type"] or "",
                status = f.status or "active",
                prio = f.prio or "0",
                pct = f.pct or "0",
                title = f.title or "",
            })
        elseif tag == "REL" then
            table.insert(state.relationships, {
                peer = f.peer or "",
                kind = f.kind or "player",
                fam = f.fam or "0",
                trust = f.trust or "0",
                friend = f.friend or "0",
                shared = f.shared or "0",
            })
        elseif tag == "LEARN" then
            table.insert(state.learning, {
                ctx = f.ctx or "",
                ok = f.ok or "0",
                fail = f.fail or "0",
                conf = f.conf or "0",
                cd = f.cd or "0",
            })
        elseif tag == "LOG" then
            if not state.logPaused then
                local cat = f.cat or f.category or "System"
                local msg = f.msg or f.message or line
                local ts = f.ts or f.time
                AppendLog(cat, msg, ts)
                sawLog = true
            end
        end
    end

    if sawLog and activeTab == "logs" then
        RefreshLogsTab()
    end
    RefreshAllUI()
end

function AFProcessAiMmoMessage(message)
    if type(message) ~= "string" then return false end
    local guid, name, body = AF_Match(message, "^%[AFBOT (%d+) ([^%]]+)%] %[FRIEND_AIMMO%]%s*(.*)$")
    if guid and body then
        state.botGuid = guid
        state.botName = name
        ParseAimmoPayload(body)
        return true
    end
    local plainBody = AF_Match(message, "^%[FRIEND_AIMMO%]%s*(.*)$")
    if plainBody then
        ParseAimmoPayload(plainBody)
        return true
    end
    return false
end

-- Chain onto AFProcessExtension automatically (same pattern as AzerothFriendInspector.lua).
local prevProcessExtension = AFProcessExtension
function AFProcessExtension(message)
    if AFProcessAiMmoMessage(message) then
        return true
    end
    if prevProcessExtension then
        return prevProcessExtension(message)
    end
    return false
end

local function BuildDrivesTab(parent)
    -- Top provenance / lease card
    local provCard = CreateInnerCard(parent, 708, 62)
    provCard:SetPoint("TOPLEFT", parent, "TOPLEFT", 0, 0)

    arcBadgeText = provCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    arcBadgeText:SetPoint("TOPLEFT", provCard, "TOPLEFT", 10, -10)

    twinkBadgeText = provCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    twinkBadgeText:SetPoint("LEFT", arcBadgeText, "RIGHT", 24, 0)

    lockBadgeText = provCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    lockBadgeText:SetPoint("TOPRIGHT", provCard, "TOPRIGHT", -116, -10)

    reconcileBtn = CreateFrame("Button", "AzerothFriendAiMmoReconcileBtn", provCard, "UIPanelButtonTemplate")
    AF_SetSize(reconcileBtn, 94, 22)
    reconcileBtn:SetPoint("TOPRIGHT", provCard, "TOPRIGHT", -10, -8)
    reconcileBtn:SetText("Reconcile")
    reconcileBtn:SetScript("OnClick", function()
        local bName = Trim(tostring(state.botName or ""))
        if bName == "" or string.lower(bName) == "none" then
            local msg = "Select a bot before requesting lease reconciliation."
            AppendLog("System", msg)
            if DEFAULT_CHAT_FRAME and DEFAULT_CHAT_FRAME.AddMessage then
                DEFAULT_CHAT_FRAME:AddMessage(COLORS.WARNING .. "[AzerothFriend AI-MMO] " .. msg .. COLORS.RESET)
            end
            RefreshAllUI()
            return
        end
        local actId = nil
        for i = 1, table.getn(state.receipts) do
            local rec = state.receipts[i]
            local rid = tonumber(rec and rec.activityId)
            if rec and (rec.indeterminate or string.upper(tostring(rec.status or "")) == "INDET") and rid and rid > 0 then
                actId = tostring(rid)
                break
            end
        end
        if not actId then
            for i = 1, table.getn(state.receipts) do
                local rec = state.receipts[i]
                local rid = tonumber(rec and rec.activityId)
                if rid and rid > 0 then
                    actId = tostring(rid)
                    break
                end
            end
        end
        if not actId then
            local msg = "No active or recent activityId found to reconcile for " .. bName .. "."
            AppendLog("System", msg)
            if DEFAULT_CHAT_FRAME and DEFAULT_CHAT_FRAME.AddMessage then
                DEFAULT_CHAT_FRAME:AddMessage(COLORS.WARNING .. "[AzerothFriend AI-MMO] " .. msg .. COLORS.RESET)
            end
            RefreshAllUI()
            return
        end
        local cmd = ".af aimmo reconcile " .. bName .. " " .. actId
        SendSayCmd(cmd)
        AppendLog("System", "Requested lease reconciliation (" .. cmd .. ")")
        RefreshAllUI()
    end)

    fenceText = provCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    fenceText:SetPoint("BOTTOMLEFT", provCard, "BOTTOMLEFT", 10, 11)

    -- Left card: 6 Drive Bars
    local driveCard = CreateInnerCard(parent, 326, 208)
    driveCard:SetPoint("TOPLEFT", provCard, "BOTTOMLEFT", 0, -8)

    local dTitle = driveCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    dTitle:SetPoint("TOPLEFT", driveCard, "TOPLEFT", 10, -8)
    dTitle:SetText(COLORS.HEADER .. "Bot Drives" .. COLORS.RESET)

    for i = 1, table.getn(DRIVE_DEFS) do
        local def = DRIVE_DEFS[i]
        local yOff = -32 - ((i - 1) * 28)

        local lbl = driveCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        lbl:SetPoint("TOPLEFT", driveCard, "TOPLEFT", 10, yOff - 2)
        lbl:SetWidth(88)
        lbl:SetJustifyH("LEFT")
        lbl:SetText(COLORS.VALUE .. def.label .. COLORS.RESET)

        local barBg = CreateFrame("Frame", nil, driveCard)
        AF_SetSize(barBg, 174, 16)
        barBg:SetPoint("TOPLEFT", driveCard, "TOPLEFT", 100, yOff)
        ApplySlateBackdrop(barBg, false)

        local bar = CreateFrame("StatusBar", nil, barBg)
        bar:SetPoint("TOPLEFT", barBg, "TOPLEFT", 2, -2)
        bar:SetPoint("BOTTOMRIGHT", barBg, "BOTTOMRIGHT", -2, 2)
        bar:SetStatusBarTexture("Interface\\TargetingFrame\\UI-StatusBar")
        bar:SetStatusBarColor(def.r, def.g, def.b, 0.95)
        bar:SetMinMaxValues(0, 100)
        bar:SetValue(0)
        driveBars[def.key] = bar

        local pctTxt = driveCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        pctTxt:SetPoint("LEFT", barBg, "RIGHT", 6, 0)
        pctTxt:SetWidth(38)
        pctTxt:SetJustifyH("RIGHT")
        pctTxt:SetText("0%")
        drivePctTexts[def.key] = pctTxt
    end

    -- Right card: 6-Receipt History
    local recCard = CreateInnerCard(parent, 374, 208)
    recCard:SetPoint("TOPLEFT", driveCard, "TOPRIGHT", 8, 0)

    local rTitle = recCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    rTitle:SetPoint("TOPLEFT", recCard, "TOPLEFT", 10, -8)
    rTitle:SetText(COLORS.HEADER .. "Recent Receipts (Last 6)" .. COLORS.RESET)

    local colY = -28
    local hAct = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    hAct:SetPoint("TOPLEFT", recCard, "TOPLEFT", 10, colY)
    hAct:SetText(COLORS.LABEL .. "Activity" .. COLORS.RESET)

    local hAdp = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    hAdp:SetPoint("TOPLEFT", recCard, "TOPLEFT", 96, colY)
    hAdp:SetText(COLORS.LABEL .. "Adapter" .. COLORS.RESET)

    local hSt = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    hSt:SetPoint("TOPLEFT", recCard, "TOPLEFT", 172, colY)
    hSt:SetText(COLORS.LABEL .. "Status" .. COLORS.RESET)

    local hGen = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    hGen:SetPoint("TOPLEFT", recCard, "TOPLEFT", 232, colY)
    hGen:SetText(COLORS.LABEL .. "Gen" .. COLORS.RESET)

    local hNote = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    hNote:SetPoint("TOPLEFT", recCard, "TOPLEFT", 268, colY)
    hNote:SetText(COLORS.LABEL .. "Note" .. COLORS.RESET)

    for i = 1, MAX_RECEIPTS do
        local ry = -48 - ((i - 1) * 25)
        local rowDiv = recCard:CreateTexture(nil, "ARTWORK")
        rowDiv:SetHeight(1)
        rowDiv:SetPoint("TOPLEFT", recCard, "TOPLEFT", 8, ry + 3)
        rowDiv:SetPoint("TOPRIGHT", recCard, "TOPRIGHT", -8, ry + 3)
        rowDiv:SetTexture(0.30, 0.36, 0.46, 0.35)

        local cAct = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        cAct:SetPoint("TOPLEFT", recCard, "TOPLEFT", 10, ry - 4)
        cAct:SetWidth(82)
        cAct:SetJustifyH("LEFT")

        local cAdp = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        cAdp:SetPoint("TOPLEFT", recCard, "TOPLEFT", 96, ry - 4)
        cAdp:SetWidth(72)
        cAdp:SetJustifyH("LEFT")

        local cSt = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        cSt:SetPoint("TOPLEFT", recCard, "TOPLEFT", 172, ry - 4)
        cSt:SetWidth(56)
        cSt:SetJustifyH("LEFT")

        local cGen = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        cGen:SetPoint("TOPLEFT", recCard, "TOPLEFT", 232, ry - 4)
        cGen:SetWidth(32)
        cGen:SetJustifyH("LEFT")

        local cNote = recCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        cNote:SetPoint("TOPLEFT", recCard, "TOPLEFT", 268, ry - 4)
        cNote:SetWidth(98)
        cNote:SetJustifyH("LEFT")

        receiptRows[i] = { activity = cAct, adapter = cAdp, status = cSt, gen = cGen, note = cNote }
    end

    -- Bottom card: 24h Hourly Rollup
    local ruCard = CreateInnerCard(parent, 708, 126)
    ruCard:SetPoint("TOPLEFT", driveCard, "BOTTOMLEFT", 0, -8)

    local ruTitle = ruCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    ruTitle:SetPoint("TOPLEFT", ruCard, "TOPLEFT", 10, -8)
    ruTitle:SetText(COLORS.HEADER .. "Since You Left (24h Hourly Rollup)" .. COLORS.RESET)

    rollupSummaryText = ruCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    rollupSummaryText:SetPoint("TOPLEFT", ruCard, "TOPLEFT", 10, -26)

    mindSummaryText = ruCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    mindSummaryText:SetPoint("TOPLEFT", ruCard, "TOPLEFT", 10, -40)

    local chartBg = CreateInnerCard(ruCard, 688, 60)
    chartBg:SetPoint("BOTTOMLEFT", ruCard, "BOTTOMLEFT", 10, 8)

    local barW = 22
    local gap = 6
    for i = 1, ROLLUP_HOURS do
        local xOff = 10 + ((i - 1) * (barW + gap))
        local tex = chartBg:CreateTexture(nil, "ARTWORK")
        tex:SetWidth(barW)
        tex:SetHeight(2)
        tex:SetPoint("BOTTOMLEFT", chartBg, "BOTTOMLEFT", xOff, 8)
        tex:SetTexture(0.28, 0.34, 0.44, 0.45)
        rollupBars[i] = tex
    end
end

local function BuildFlagsTab(parent)
    local info = parent:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    info:SetPoint("TOPLEFT", parent, "TOPLEFT", 2, -2)
    info:SetText(COLORS.LABEL .. "Click any toggle to dispatch " .. COLORS.CYAN .. ".af aimmo flag <name> <on|off>" .. COLORS.LABEL .. " immediately." .. COLORS.RESET)

    local cardW = 348
    local cardH = 33
    local colGap = 12
    local rowGap = 2

    for i = 1, table.getn(FLAG_DEFS) do
        local def = FLAG_DEFS[i]
        local zeroIdx = i - 1
        local col = math.mod(zeroIdx, 2)
        local row = math.floor(zeroIdx / 2)
        local xOff = col * (cardW + colGap)
        local yOff = -20 - (row * (cardH + rowGap))

        local card = CreateInnerCard(parent, cardW, cardH)
        card:SetPoint("TOPLEFT", parent, "TOPLEFT", xOff, yOff)

        local t = card:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        t:SetPoint("TOPLEFT", card, "TOPLEFT", 10, -4)
        t:SetText(COLORS.VALUE .. def.title .. COLORS.RESET)

        local d = card:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        d:SetPoint("TOPLEFT", card, "TOPLEFT", 10, -17)
        d:SetWidth(262)
        d:SetJustifyH("LEFT")
        d:SetText(COLORS.MUTED .. def.desc .. COLORS.RESET)

        local keyName = def.key
        local btn = CreateFrame("Button", "AzerothFriendAiMmoFlag_" .. keyName, card, "UIPanelButtonTemplate")
        AF_SetSize(btn, 58, 20)
        btn:SetPoint("RIGHT", card, "RIGHT", -8, 0)
        if state.flags[keyName] then
            btn:SetText(COLORS.SUCCESS .. "ON" .. COLORS.RESET)
        else
            btn:SetText(COLORS.ALERT .. "OFF" .. COLORS.RESET)
        end
        btn:SetScript("OnClick", function()
            local nextState = not (state.flags[keyName] and true or false)
            state.flags[keyName] = nextState
            local arg = nextState and "on" or "off"
            SendSayCmd(".af aimmo flag " .. keyName .. " " .. arg)
            AppendLog("System", "Toggled flag " .. keyName .. " -> " .. arg)
            RefreshFlagsTab()
        end)
        flagButtons[keyName] = btn
    end
end

local function BuildOptionsTab(parent)
    -- Execution Mode card
    local modeCard = CreateInnerCard(parent, 708, 48)
    modeCard:SetPoint("TOPLEFT", parent, "TOPLEFT", 0, 0)

    local mLbl = modeCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    mLbl:SetPoint("TOPLEFT", modeCard, "TOPLEFT", 12, -9)
    mLbl:SetText(COLORS.HEADER .. "Exec Mode:" .. COLORS.RESET)

    for i = 1, table.getn(RUNTIME_MODES) do
        local rDef = RUNTIME_MODES[i]
        local modeKey = rDef.key
        local btn = CreateFrame("Button", "AzerothFriendAiMmoExecMode_" .. modeKey, modeCard, "UIPanelButtonTemplate")
        AF_SetSize(btn, 124, 22)
        btn:SetPoint("TOPLEFT", modeCard, "TOPLEFT", 126 + ((i - 1) * 138), -5)
        btn:SetText(rDef.label)
        btn:SetScript("OnClick", function()
            state.mode.global = modeKey
            SendSayCmd(".af aimmo mode " .. modeKey)
            AppendLog("System", "Set execution mode -> " .. modeKey)
            RefreshOptionsTab()
        end)
        runtimeModeButtons[modeKey] = btn
    end

    runtimeModeStatusText = modeCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    runtimeModeStatusText:SetPoint("BOTTOMLEFT", modeCard, "BOTTOMLEFT", 12, 6)
    runtimeModeStatusText:SetWidth(684)
    runtimeModeStatusText:SetJustifyH("LEFT")

    -- Router mode card
    local routerCard = CreateInnerCard(parent, 708, 34)
    routerCard:SetPoint("TOPLEFT", modeCard, "BOTTOMLEFT", 0, -4)

    local rLbl = routerCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    rLbl:SetPoint("LEFT", routerCard, "LEFT", 12, 0)
    rLbl:SetText(COLORS.HEADER .. "Router Mode:" .. COLORS.RESET)

    for i = 1, table.getn(ROUTER_MODES) do
        local mDef = ROUTER_MODES[i]
        local modeKey = mDef.key
        local btn = CreateFrame("Button", "AzerothFriendAiMmoRouter_" .. modeKey, routerCard, "UIPanelButtonTemplate")
        AF_SetSize(btn, 146, 22)
        btn:SetPoint("LEFT", routerCard, "LEFT", 126 + ((i - 1) * 156), 0)
        btn:SetText(mDef.label)
        btn:SetScript("OnClick", function()
            state.cfg.router_mode = modeKey
            SendSayCmd(".af aimmo set router_mode " .. modeKey)
            AppendLog("System", "Set router_mode -> " .. modeKey)
            RefreshOptionsTab()
        end)
        routerButtons[modeKey] = btn
    end

    -- Left column: Budget card
    local budgetCard = CreateInnerCard(parent, 326, 156)
    budgetCard:SetPoint("TOPLEFT", routerCard, "BOTTOMLEFT", 0, -6)

    local bTitle = budgetCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    bTitle:SetPoint("TOPLEFT", budgetCard, "TOPLEFT", 10, -8)
    bTitle:SetText(COLORS.HEADER .. "Budget & Circuit Breaker" .. COLORS.RESET)

    budgetInfoText = budgetCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    budgetInfoText:SetPoint("TOPLEFT", budgetCard, "TOPLEFT", 10, -30)
    budgetInfoText:SetWidth(306)
    budgetInfoText:SetJustifyH("LEFT")

    breakerText = budgetCard:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
    breakerText:SetPoint("TOPLEFT", budgetCard, "TOPLEFT", 10, -76)

    panicStatusText = budgetCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    panicStatusText:SetPoint("TOPLEFT", budgetCard, "TOPLEFT", 10, -98)
    panicStatusText:SetText(COLORS.LABEL .. "Paid LLM: " .. COLORS.SUCCESS .. "RUNNING" .. COLORS.RESET)

    panicBtn = CreateFrame("Button", "AzerothFriendAiMmoPanicBtn", budgetCard, "UIPanelButtonTemplate")
    AF_SetSize(panicBtn, 306, 28)
    panicBtn:SetPoint("BOTTOMLEFT", budgetCard, "BOTTOMLEFT", 10, 12)
    panicBtn:SetText(COLORS.SUCCESS .. "PAUSE PAID LLM" .. COLORS.RESET)
    panicBtn:SetScript("OnClick", function()
        if state.llmPaused then
            state.llmPaused = false
            SendSayCmd(".af aimmo panic off")
            AppendLog("Budget", "Panic cleared: resumed paid LLM (.af aimmo panic off)")
        else
            state.llmPaused = true
            SendSayCmd(".af aimmo panic on")
            AppendLog("Budget", "Panic engaged: paused paid LLM (.af aimmo panic on)")
        end
        RefreshOptionsTab()
    end)

    -- Left column: EWMA Market & World Caps card
    local marketCard = CreateInnerCard(parent, 326, 162)
    marketCard:SetPoint("TOPLEFT", budgetCard, "BOTTOMLEFT", 0, -6)

    local mTitle = marketCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    mTitle:SetPoint("TOPLEFT", marketCard, "TOPLEFT", 10, -8)
    mTitle:SetText(COLORS.HEADER .. "EWMA Market & World Caps" .. COLORS.RESET)

    marketInfoText = marketCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    marketInfoText:SetPoint("TOPLEFT", marketCard, "TOPLEFT", 10, -32)
    marketInfoText:SetWidth(306)
    marketInfoText:SetJustifyH("LEFT")

    -- Right column: Editable Options
    local optCard = CreateInnerCard(parent, 374, 324)
    optCard:SetPoint("TOPLEFT", budgetCard, "TOPRIGHT", 8, 0)

    local oTitle = optCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    oTitle:SetPoint("TOPLEFT", optCard, "TOPLEFT", 10, -8)
    oTitle:SetText(COLORS.HEADER .. "Editable Options" .. COLORS.RESET)

    for i = 1, table.getn(OPTION_DEFS) do
        local def = OPTION_DEFS[i]
        local optKey = def.key
        local yOff = -28 - ((i - 1) * 29)

        local lbl = optCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        lbl:SetPoint("TOPLEFT", optCard, "TOPLEFT", 12, yOff - 5)
        lbl:SetWidth(152)
        lbl:SetJustifyH("LEFT")
        lbl:SetText(COLORS.VALUE .. def.label .. COLORS.RESET)

        local eb = CreateFrame("EditBox", "AzerothFriendAiMmoOpt_" .. optKey, optCard)
        AF_SetSize(eb, 118, 22)
        eb:SetPoint("TOPLEFT", optCard, "TOPLEFT", 170, yOff)
        eb:SetAutoFocus(false)
        eb:SetFontObject(GameFontHighlightSmall)
        eb:SetTextInsets(6, 6, 2, 2)
        ApplySlateBackdrop(eb, false)
        eb:SetText(def.default)
        AF_TrackFocus(eb)
        eb:SetScript("OnEscapePressed", function() this:ClearFocus() end)
        eb:SetScript("OnEnterPressed", function()
            local val = Trim(this:GetText() or "")
            if val ~= "" then
                state.cfg[optKey] = val
                SendSayCmd(".af aimmo set " .. optKey .. " " .. val)
                AppendLog("System", "Set " .. optKey .. " -> " .. val)
            end
            this:ClearFocus()
        end)
        optionInputs[optKey] = eb

        local applyBtn = CreateFrame("Button", "AzerothFriendAiMmoApply_" .. optKey, optCard, "UIPanelButtonTemplate")
        AF_SetSize(applyBtn, 62, 22)
        applyBtn:SetPoint("LEFT", eb, "RIGHT", 8, 0)
        applyBtn:SetText("Apply")
        applyBtn:SetScript("OnClick", function()
            local val = Trim(eb:GetText() or "")
            if val ~= "" then
                state.cfg[optKey] = val
                SendSayCmd(".af aimmo set " .. optKey .. " " .. val)
                AppendLog("System", "Set " .. optKey .. " -> " .. val)
                eb:ClearFocus()
            end
        end)
    end
end

local function BuildLogsTab(parent)
    local bar = CreateInnerCard(parent, 708, 38)
    bar:SetPoint("TOPLEFT", parent, "TOPLEFT", 0, 0)

    local xOff = 8
    for i = 1, table.getn(LOG_FILTERS) do
        local fName = LOG_FILTERS[i]
        local w = (string.len(fName) > 6) and 68 or 58
        local btn = CreateFrame("Button", "AzerothFriendAiMmoLogFilter_" .. fName, bar, "UIPanelButtonTemplate")
        AF_SetSize(btn, w, 22)
        btn:SetPoint("LEFT", bar, "LEFT", xOff, 0)
        btn:SetText(fName)
        btn:SetScript("OnClick", function()
            state.logFilter = fName
            RefreshLogsTab()
        end)
        logFilterButtons[fName] = btn
        xOff = xOff + w + 4
    end

    local clearBtn = CreateFrame("Button", "AzerothFriendAiMmoLogClearBtn", bar, "UIPanelButtonTemplate")
    AF_SetSize(clearBtn, 56, 22)
    clearBtn:SetPoint("RIGHT", bar, "RIGHT", -8, 0)
    clearBtn:SetText("Clear")
    clearBtn:SetScript("OnClick", function()
        EnsureSavedLogs()
        state.logs = {}
        AzerothFriendUIDB.aimmoLogs = state.logs
        RefreshLogsTab()
    end)

    local refBtn = CreateFrame("Button", "AzerothFriendAiMmoLogRefreshBtn", bar, "UIPanelButtonTemplate")
    AF_SetSize(refBtn, 62, 22)
    refBtn:SetPoint("RIGHT", clearBtn, "LEFT", -6, 0)
    refBtn:SetText("Refresh")
    refBtn:SetScript("OnClick", function()
        SendSayCmd(".af aimmo status")
        RefreshLogsTab()
    end)

    logPauseBtn = CreateFrame("Button", "AzerothFriendAiMmoLogPauseBtn", bar, "UIPanelButtonTemplate")
    AF_SetSize(logPauseBtn, 62, 22)
    logPauseBtn:SetPoint("RIGHT", refBtn, "LEFT", -6, 0)
    logPauseBtn:SetText("Pause")
    logPauseBtn:SetScript("OnClick", function()
        state.logPaused = not state.logPaused
        RefreshLogsTab()
    end)

    local logBg = CreateInnerCard(parent, 708, 366)
    logBg:SetPoint("TOPLEFT", bar, "BOTTOMLEFT", 0, -8)

    logScrollFrame = CreateFrame("ScrollFrame", "AzerothFriendAiMmoLogScroll", logBg, "UIPanelScrollFrameTemplate")
    logScrollFrame:SetPoint("TOPLEFT", logBg, "TOPLEFT", 8, -8)
    logScrollFrame:SetPoint("BOTTOMRIGHT", logBg, "BOTTOMRIGHT", -28, 8)

    logScrollChild = CreateFrame("Frame", "AzerothFriendAiMmoLogScrollChild", logScrollFrame)
    AF_SetSize(logScrollChild, 668, 320)
    if logScrollFrame.SetScrollChild then
        logScrollFrame:SetScrollChild(logScrollChild)
    end

    logBodyText = logScrollChild:CreateFontString("AzerothFriendAiMmoLogBody", "OVERLAY", "GameFontHighlightSmall")
    logBodyText:SetPoint("TOPLEFT", logScrollChild, "TOPLEFT", 4, -4)
    logBodyText:SetWidth(660)
    logBodyText:SetJustifyH("LEFT")
    logBodyText:SetJustifyV("TOP")

    AF_EnableMouseWheelScroll(logScrollFrame, 36, { logScrollChild })
end

local function BuildGatesTab(parent)
    local info = parent:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    info:SetPoint("TOPLEFT", parent, "TOPLEFT", 2, -2)
    info:SetText(COLORS.LABEL .. "Acceptance gates track manual/runtime checks via " .. COLORS.CYAN .. ".af aimmo gate <name> <status>" .. COLORS.LABEL .. "." .. COLORS.RESET)

    local cardH = 68
    local gap = 10
    for i = 1, table.getn(GATE_DEFS) do
        local def = GATE_DEFS[i]
        local gKey = def.key
        local yOff = -24 - ((i - 1) * (cardH + gap))

        local card = CreateInnerCard(parent, 708, cardH)
        card:SetPoint("TOPLEFT", parent, "TOPLEFT", 0, yOff)

        local title = card:CreateFontString(nil, "OVERLAY", "GameFontNormal")
        title:SetPoint("TOPLEFT", card, "TOPLEFT", 12, -12)
        title:SetText(COLORS.VALUE .. def.title .. COLORS.MUTED .. "  (" .. gKey .. ")" .. COLORS.RESET)

        local badge = card:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
        badge:SetPoint("LEFT", title, "RIGHT", 14, 0)
        badge:SetText(COLORS.WARNING .. "[PENDING]" .. COLORS.RESET)

        local note = card:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        note:SetPoint("BOTTOMLEFT", card, "BOTTOMLEFT", 12, 12)
        note:SetWidth(460)
        note:SetJustifyH("LEFT")
        note:SetText(COLORS.MUTED .. "No note recorded." .. COLORS.RESET)

        local resetBtn = CreateFrame("Button", "AzerothFriendAiMmoGateReset_" .. gKey, card, "UIPanelButtonTemplate")
        AF_SetSize(resetBtn, 60, 24)
        resetBtn:SetPoint("RIGHT", card, "RIGHT", -12, 0)
        resetBtn:SetText("Reset")
        resetBtn:SetScript("OnClick", function()
            state.gates[gKey].status = "PENDING"
            SendSayCmd(".af aimmo gate " .. gKey .. " pending")
            AppendLog("System", "Gate " .. gKey .. " -> pending")
            RefreshGatesTab()
        end)

        local failBtn = CreateFrame("Button", "AzerothFriendAiMmoGateFail_" .. gKey, card, "UIPanelButtonTemplate")
        AF_SetSize(failBtn, 56, 24)
        failBtn:SetPoint("RIGHT", resetBtn, "LEFT", -6, 0)
        failBtn:SetText(COLORS.ALERT .. "Fail" .. COLORS.RESET)
        failBtn:SetScript("OnClick", function()
            state.gates[gKey].status = "FAILED"
            SendSayCmd(".af aimmo gate " .. gKey .. " failed")
            AppendLog("System", "Gate " .. gKey .. " -> failed")
            RefreshGatesTab()
        end)

        local passBtn = CreateFrame("Button", "AzerothFriendAiMmoGatePass_" .. gKey, card, "UIPanelButtonTemplate")
        AF_SetSize(passBtn, 56, 24)
        passBtn:SetPoint("RIGHT", failBtn, "LEFT", -6, 0)
        passBtn:SetText(COLORS.SUCCESS .. "Pass" .. COLORS.RESET)
        passBtn:SetScript("OnClick", function()
            state.gates[gKey].status = "PASSED"
            SendSayCmd(".af aimmo gate " .. gKey .. " passed")
            AppendLog("System", "Gate " .. gKey .. " -> passed")
            RefreshGatesTab()
        end)

        gateRowWidgets[gKey] = { badge = badge, note = note }
    end
end

local function BuildDiaryTab(parent)
    local bar = CreateInnerCard(parent, 708, 38)
    bar:SetPoint("TOPLEFT", parent, "TOPLEFT", 0, 0)

    local xOff = 8
    for i = 1, table.getn(DIARY_FILTERS) do
        local fName = DIARY_FILTERS[i]
        local w = 54
        if string.len(fName) >= 9 then
            w = 74
        elseif string.len(fName) >= 7 then
            w = 64
        end
        local btn = CreateFrame("Button", "AzerothFriendAiMmoDiaryFilter_" .. fName, bar, "UIPanelButtonTemplate")
        AF_SetSize(btn, w, 22)
        btn:SetPoint("LEFT", bar, "LEFT", xOff, 0)
        btn:SetText(fName)
        btn:SetScript("OnClick", function()
            state.diaryFilter = fName
            RefreshDiaryTab()
        end)
        diaryFilterButtons[fName] = btn
        xOff = xOff + w + 4
    end

    local refBtn = CreateFrame("Button", "AzerothFriendAiMmoDiaryRefreshBtn", bar, "UIPanelButtonTemplate")
    AF_SetSize(refBtn, 68, 22)
    refBtn:SetPoint("RIGHT", bar, "RIGHT", -8, 0)
    refBtn:SetText("Refresh")
    refBtn:SetScript("OnClick", function()
        local cmd = ".af aimmo diary" .. BotCmdArg()
        SendSayCmd(cmd)
        AppendLog("System", "Requested companion journal (" .. cmd .. ")")
        RefreshDiaryTab()
    end)

    local condBtn = CreateFrame("Button", "AzerothFriendAiMmoDiaryCondenseBtn", bar, "UIPanelButtonTemplate")
    AF_SetSize(condBtn, 96, 22)
    condBtn:SetPoint("RIGHT", refBtn, "LEFT", -6, 0)
    condBtn:SetText("Condense Now")
    condBtn:SetScript("OnClick", function()
        local cmd = ".af aimmo condense" .. BotCmdArg()
        SendSayCmd(cmd)
        AppendLog("System", "Requested memory condensation (" .. cmd .. ")")
        RefreshDiaryTab()
    end)

    local diaryBg = CreateInnerCard(parent, 708, 366)
    diaryBg:SetPoint("TOPLEFT", bar, "BOTTOMLEFT", 0, -8)

    diaryScrollFrame = CreateFrame("ScrollFrame", "AzerothFriendAiMmoDiaryScroll", diaryBg, "UIPanelScrollFrameTemplate")
    diaryScrollFrame:SetPoint("TOPLEFT", diaryBg, "TOPLEFT", 8, -8)
    diaryScrollFrame:SetPoint("BOTTOMRIGHT", diaryBg, "BOTTOMRIGHT", -28, 8)

    diaryScrollChild = CreateFrame("Frame", "AzerothFriendAiMmoDiaryScrollChild", diaryScrollFrame)
    AF_SetSize(diaryScrollChild, 668, 320)
    if diaryScrollFrame.SetScrollChild then
        diaryScrollFrame:SetScrollChild(diaryScrollChild)
    end

    diaryBodyText = diaryScrollChild:CreateFontString("AzerothFriendAiMmoDiaryBody", "OVERLAY", "GameFontHighlightSmall")
    diaryBodyText:SetPoint("TOPLEFT", diaryScrollChild, "TOPLEFT", 4, -4)
    diaryBodyText:SetWidth(660)
    diaryBodyText:SetJustifyH("LEFT")
    diaryBodyText:SetJustifyV("TOP")

    AF_EnableMouseWheelScroll(diaryScrollFrame, 36, { diaryScrollChild })
end

local function BuildApiTab(parent)
    local topCard = CreateInnerCard(parent, 708, 120)
    topCard:SetPoint("TOPLEFT", parent, "TOPLEFT", 0, 0)

    local tTitle = topCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    tTitle:SetPoint("TOPLEFT", topCard, "TOPLEFT", 10, -8)
    tTitle:SetText(COLORS.HEADER .. "LLM Router & API Endpoint (Live — No Raw Keys Sent)" .. COLORS.RESET)

    apiModeStatusText = topCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    apiModeStatusText:SetPoint("TOPLEFT", topCard, "TOPLEFT", 10, -26)
    apiModeStatusText:SetWidth(688)
    apiModeStatusText:SetJustifyH("LEFT")

    for i = 1, table.getn(API_OPTION_DEFS) do
        local def = API_OPTION_DEFS[i]
        local optKey = def.key
        local yOff = -44 - ((i - 1) * 24)

        local lbl = topCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        lbl:SetPoint("TOPLEFT", topCard, "TOPLEFT", 12, yOff - 4)
        lbl:SetWidth(150)
        lbl:SetJustifyH("LEFT")
        lbl:SetText(COLORS.VALUE .. def.label .. COLORS.RESET)

        local eb = CreateFrame("EditBox", "AzerothFriendAiMmoApi_" .. optKey, topCard)
        AF_SetSize(eb, 360, 20)
        eb:SetPoint("TOPLEFT", topCard, "TOPLEFT", 168, yOff)
        eb:SetAutoFocus(false)
        eb:SetFontObject(GameFontHighlightSmall)
        eb:SetTextInsets(6, 6, 2, 2)
        ApplySlateBackdrop(eb, false)
        eb:SetText(def.default)
        AF_TrackFocus(eb)
        eb:SetScript("OnEscapePressed", function() this:ClearFocus() end)
        eb:SetScript("OnEnterPressed", function()
            local val = Trim(this:GetText() or "")
            if val ~= "" then
                state.cfg[optKey] = val
                SendSayCmd(".af aimmo set " .. optKey .. " " .. val)
                AppendLog("System", "Set " .. optKey .. " -> " .. val)
            end
            this:ClearFocus()
        end)
        apiOptionInputs[optKey] = eb

        local applyBtn = CreateFrame("Button", "AzerothFriendAiMmoApiApply_" .. optKey, topCard, "UIPanelButtonTemplate")
        AF_SetSize(applyBtn, 68, 20)
        applyBtn:SetPoint("LEFT", eb, "RIGHT", 8, 0)
        applyBtn:SetText("Apply")
        applyBtn:SetScript("OnClick", function()
            local val = Trim(eb:GetText() or "")
            if val ~= "" then
                state.cfg[optKey] = val
                SendSayCmd(".af aimmo set " .. optKey .. " " .. val)
                AppendLog("System", "Set " .. optKey .. " -> " .. val)
                eb:ClearFocus()
            end
        end)
    end

    local matCard = CreateInnerCard(parent, 708, 286)
    matCard:SetPoint("TOPLEFT", topCard, "BOTTOMLEFT", 0, -6)

    local mTitle = matCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    mTitle:SetPoint("TOPLEFT", matCard, "TOPLEFT", 10, -8)
    mTitle:SetText(COLORS.HEADER .. "Per-Subsystem Execution Backend Matrix (.af aimmo submode)" .. COLORS.RESET)

    for i = 1, table.getn(SUBSYSTEM_DEFS) do
        local sDef = SUBSYSTEM_DEFS[i]
        local sKey = sDef.key
        local yOff = -28 - ((i - 1) * 25)

        local lbl = matCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        lbl:SetPoint("TOPLEFT", matCard, "TOPLEFT", 12, yOff - 4)
        lbl:SetWidth(180)
        lbl:SetJustifyH("LEFT")
        lbl:SetText(COLORS.VALUE .. sDef.label .. COLORS.MUTED .. " (" .. sKey .. ")" .. COLORS.RESET)

        submodeButtons[sKey] = {}
        for j = 1, table.getn(SUBSYSTEM_MODES) do
            local mKey = SUBSYSTEM_MODES[j]
            local btn = CreateFrame("Button", "AzerothFriendAiMmoSub_" .. sKey .. "_" .. mKey, matCard, "UIPanelButtonTemplate")
            AF_SetSize(btn, 108, 20)
            btn:SetPoint("TOPLEFT", matCard, "TOPLEFT", 204 + ((j - 1) * 116), yOff)
            btn:SetText(mKey)
            btn:SetScript("OnClick", function()
                state.mode[sKey] = mKey
                SendSayCmd(".af aimmo submode " .. sKey .. " " .. mKey)
                AppendLog("System", "Set submode " .. sKey .. " -> " .. mKey)
                RefreshApiTab()
            end)
            submodeButtons[sKey][mKey] = btn
        end
    end
end

local function BuildBehaviorTab(parent)
    -- Row 1: One-click real-time behavior presets
    local pCard = CreateInnerCard(parent, 708, 72)
    pCard:SetPoint("TOPLEFT", parent, "TOPLEFT", 0, 0)

    local pTitle = pCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    pTitle:SetPoint("TOPLEFT", pCard, "TOPLEFT", 10, -8)
    pTitle:SetText(COLORS.HEADER .. "One-Click Live Behavior Presets" .. COLORS.RESET)

    behaviorStatusText = pCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    behaviorStatusText:SetPoint("TOPRIGHT", pCard, "TOPRIGHT", -10, -10)

    for i = 1, table.getn(BEHAVIOR_PRESETS) do
        local preset = BEHAVIOR_PRESETS[i]
        local btn = CreateFrame("Button", "AzerothFriendAiMmoPreset_" .. preset.key, pCard, "UIPanelButtonTemplate")
        AF_SetSize(btn, 162, 24)
        btn:SetPoint("TOPLEFT", pCard, "TOPLEFT", 10 + ((i - 1) * 172), -28)
        btn:SetText(preset.label)
        btn:SetScript("OnClick", function()
            for j = 1, table.getn(preset.cmds) do
                SendSayCmd(preset.cmds[j])
            end
            AppendLog("System", "Applied preset [" .. preset.label .. "]: " .. preset.note)
            SendSayCmd(".af aimmo status")
        end)
    end

    local pNote = pCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    pNote:SetPoint("BOTTOMLEFT", pCard, "BOTTOMLEFT", 10, 5)
    pNote:SetText(COLORS.MUTED .. "Presets apply immediately over .af aimmo flags/modes without restarting mangosd." .. COLORS.RESET)

    -- Left column: Orphan Reaper & Reply Cooldown tuning
    local rCard = CreateInnerCard(parent, 348, 220)
    rCard:SetPoint("TOPLEFT", pCard, "BOTTOMLEFT", 0, -6)

    local rTitle = rCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    rTitle:SetPoint("TOPLEFT", rCard, "TOPLEFT", 10, -8)
    rTitle:SetText(COLORS.HEADER .. "Chat Reply & Orphan Reaper Tuning" .. COLORS.RESET)

    for i = 1, table.getn(BEHAVIOR_OPTION_DEFS) do
        local def = BEHAVIOR_OPTION_DEFS[i]
        local optKey = def.key
        local yOff = -32 - ((i - 1) * 32)

        local lbl = rCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        lbl:SetPoint("TOPLEFT", rCard, "TOPLEFT", 10, yOff - 5)
        lbl:SetWidth(148)
        lbl:SetJustifyH("LEFT")
        lbl:SetText(COLORS.VALUE .. def.label .. COLORS.RESET)

        local eb = CreateFrame("EditBox", "AzerothFriendAiMmoBeh_" .. optKey, rCard)
        AF_SetSize(eb, 108, 22)
        eb:SetPoint("TOPLEFT", rCard, "TOPLEFT", 162, yOff)
        eb:SetAutoFocus(false)
        eb:SetFontObject(GameFontHighlightSmall)
        eb:SetTextInsets(6, 6, 2, 2)
        ApplySlateBackdrop(eb, false)
        eb:SetText(def.default)
        AF_TrackFocus(eb)
        eb:SetScript("OnEscapePressed", function() this:ClearFocus() end)
        eb:SetScript("OnEnterPressed", function()
            local val = Trim(this:GetText() or "")
            if val ~= "" then
                state.cfg[optKey] = val
                SendSayCmd(".af aimmo set " .. optKey .. " " .. val)
                AppendLog("System", "Set " .. optKey .. " -> " .. val)
            end
            this:ClearFocus()
        end)
        behaviorOptionInputs[optKey] = eb

        local applyBtn = CreateFrame("Button", "AzerothFriendAiMmoBehApply_" .. optKey, rCard, "UIPanelButtonTemplate")
        AF_SetSize(applyBtn, 60, 22)
        applyBtn:SetPoint("LEFT", eb, "RIGHT", 6, 0)
        applyBtn:SetText("Apply")
        applyBtn:SetScript("OnClick", function()
            local val = Trim(eb:GetText() or "")
            if val ~= "" then
                state.cfg[optKey] = val
                SendSayCmd(".af aimmo set " .. optKey .. " " .. val)
                AppendLog("System", "Set " .. optKey .. " -> " .. val)
                eb:ClearFocus()
            end
        end)
    end

    -- Right column: Validated Tool-Call Actions (v1.7.0 8-action allowlist)
    local toolCard = CreateInnerCard(parent, 352, 220)
    toolCard:SetPoint("TOPLEFT", rCard, "TOPRIGHT", 8, 0)

    local toolTitle = toolCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    toolTitle:SetPoint("TOPLEFT", toolCard, "TOPLEFT", 10, -8)
    toolTitle:SetText(COLORS.HEADER .. "Validated Tool Calls (8 Allowlisted)" .. COLORS.RESET)

    local nLbl = toolCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    nLbl:SetPoint("TOPLEFT", toolCard, "TOPLEFT", 10, -30)
    nLbl:SetText(COLORS.LABEL .. "Optional Note (max 140 chars):" .. COLORS.RESET)

    toolNoteInput = CreateFrame("EditBox", "AzerothFriendAiMmoToolNote", toolCard)
    AF_SetSize(toolNoteInput, 330, 22)
    toolNoteInput:SetPoint("TOPLEFT", toolCard, "TOPLEFT", 10, -46)
    toolNoteInput:SetAutoFocus(false)
    toolNoteInput:SetFontObject(GameFontHighlightSmall)
    toolNoteInput:SetTextInsets(6, 6, 2, 2)
    ApplySlateBackdrop(toolNoteInput, false)
    AF_TrackFocus(toolNoteInput)
    toolNoteInput:SetScript("OnEscapePressed", function() this:ClearFocus() end)

    for i = 1, table.getn(TOOL_ACTION_DEFS) do
        local tDef = TOOL_ACTION_DEFS[i]
        local tKey = tDef.key
        local zeroIdx = i - 1
        local col = math.mod(zeroIdx, 2)
        local row = math.floor(zeroIdx / 2)
        local btn = CreateFrame("Button", "AzerothFriendAiMmoTool_" .. tKey, toolCard, "UIPanelButtonTemplate")
        AF_SetSize(btn, 160, 26)
        btn:SetPoint("TOPLEFT", toolCard, "TOPLEFT", 10 + (col * 170), -78 - (row * 34))
        btn:SetText(tDef.label)
        btn:SetScript("OnClick", function()
            local bName = Trim(tostring(state.botName or ""))
            if bName == "" or bName == "None" then
                AppendLog("System", "Select a companion bot before running tool " .. tKey)
                return
            end
            local note = Trim(toolNoteInput and toolNoteInput:GetText() or "")
            local cmd = ".af aimmo tool " .. bName .. " " .. tKey
            if note ~= "" then
                cmd = cmd .. " 0 " .. note
            end
            SendSayCmd(cmd)
            AppendLog("System", "Dispatched tool " .. tKey .. " for " .. bName)
        end)
    end
end

local function BuildBrainTab(parent)
    -- Top card: Autonomy level selector + Refresh Brain button
    local topCard = CreateInnerCard(parent, 708, 68)
    topCard:SetPoint("TOPLEFT", parent, "TOPLEFT", 0, 0)

    local tTitle = topCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    tTitle:SetPoint("TOPLEFT", topCard, "TOPLEFT", 10, -8)
    tTitle:SetText(COLORS.HEADER .. "Living Brain Inspector & Autonomy Level" .. COLORS.RESET)

    local refBtn = CreateFrame("Button", "AzerothFriendAiMmoBrainRefreshBtn", topCard, "UIPanelButtonTemplate")
    AF_SetSize(refBtn, 108, 22)
    refBtn:SetPoint("TOPRIGHT", topCard, "TOPRIGHT", -10, -6)
    refBtn:SetText("Refresh Brain")
    refBtn:SetScript("OnClick", function()
        local bName = Trim(tostring(state.botName or ""))
        if bName == "" or string.lower(bName) == "none" then
            local msg = "Select a bot before refreshing Brain Inspector."
            AppendLog("System", msg)
            if DEFAULT_CHAT_FRAME and DEFAULT_CHAT_FRAME.AddMessage then
                DEFAULT_CHAT_FRAME:AddMessage(COLORS.WARNING .. "[AzerothFriend AI-MMO] " .. msg .. COLORS.RESET)
            end
            RefreshBrainTab()
            return
        end
        local cmd = ".af aimmo brain " .. bName
        SendSayCmd(cmd)
        AppendLog("System", "Requested brain inspector (" .. cmd .. ")")
        RefreshBrainTab()
    end)

    for i = 1, table.getn(AUTONOMY_LEVELS) do
        local aDef = AUTONOMY_LEVELS[i]
        local numStr = aDef.num
        local keyStr = aDef.key
        local btn = CreateFrame("Button", "AzerothFriendAiMmoAutonomy_" .. numStr, topCard, "UIPanelButtonTemplate")
        AF_SetSize(btn, 128, 24)
        btn:SetPoint("TOPLEFT", topCard, "TOPLEFT", 10 + ((i - 1) * 138), -34)
        btn:SetText(aDef.label)
        btn:SetScript("OnClick", function()
            local bName = Trim(tostring(state.botName or ""))
            if bName == "" or string.lower(bName) == "none" then
                local msg = "Select a bot before setting autonomy level."
                AppendLog("System", msg)
                if DEFAULT_CHAT_FRAME and DEFAULT_CHAT_FRAME.AddMessage then
                    DEFAULT_CHAT_FRAME:AddMessage(COLORS.WARNING .. "[AzerothFriend AI-MMO] " .. msg .. COLORS.RESET)
                end
                RefreshBrainTab()
                return
            end
            state.brain.autonomy = keyStr
            local cmd = ".af aimmo autonomy " .. bName .. " " .. numStr
            SendSayCmd(cmd)
            AppendLog("System", "Set autonomy " .. bName .. " -> " .. numStr .. " (" .. keyStr .. ")")
            RefreshBrainTab()
        end)
        brainAutonomyButtons[numStr] = btn
    end

    -- Observable State card
    local stateCard = CreateInnerCard(parent, 708, 78)
    stateCard:SetPoint("TOPLEFT", topCard, "BOTTOMLEFT", 0, -6)

    local sTitle = stateCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    sTitle:SetPoint("TOPLEFT", stateCard, "TOPLEFT", 10, -8)
    sTitle:SetText(COLORS.HEADER .. "Observable State" .. COLORS.RESET)

    brainSummaryText = stateCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    brainSummaryText:SetPoint("TOPLEFT", stateCard, "TOPLEFT", 10, -28)
    brainSummaryText:SetWidth(688)
    brainSummaryText:SetJustifyH("LEFT")
    brainSummaryText:SetJustifyV("TOP")

    -- Middle row: Personality (9 traits) + Simulated Needs (7 needs)
    local persCard = CreateInnerCard(parent, 396, 88)
    persCard:SetPoint("TOPLEFT", stateCard, "BOTTOMLEFT", 0, -6)

    local pTitle = persCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    pTitle:SetPoint("TOPLEFT", persCard, "TOPLEFT", 10, -8)
    pTitle:SetText(COLORS.HEADER .. "Personality (9 Traits)" .. COLORS.RESET)

    brainPersonalityText = persCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    brainPersonalityText:SetPoint("TOPLEFT", persCard, "TOPLEFT", 10, -28)
    brainPersonalityText:SetWidth(376)
    brainPersonalityText:SetJustifyH("LEFT")
    brainPersonalityText:SetJustifyV("TOP")

    local needsCard = CreateInnerCard(parent, 304, 88)
    needsCard:SetPoint("TOPLEFT", persCard, "TOPRIGHT", 8, 0)

    local nTitle = needsCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    nTitle:SetPoint("TOPLEFT", needsCard, "TOPLEFT", 10, -8)
    nTitle:SetText(COLORS.HEADER .. "Needs (7 Simulated)" .. COLORS.RESET)

    brainNeedsText = needsCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    brainNeedsText:SetPoint("TOPLEFT", needsCard, "TOPLEFT", 10, -28)
    brainNeedsText:SetWidth(284)
    brainNeedsText:SetJustifyH("LEFT")
    brainNeedsText:SetJustifyV("TOP")

    -- Bottom row: Ambitions / Relationships / Tactical Learning
    local ambCard = CreateInnerCard(parent, 230, 158)
    ambCard:SetPoint("TOPLEFT", persCard, "BOTTOMLEFT", 0, -6)

    local aTitle = ambCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    aTitle:SetPoint("TOPLEFT", ambCard, "TOPLEFT", 10, -8)
    aTitle:SetText(COLORS.HEADER .. "Ambitions" .. COLORS.RESET)

    brainAmbitionsText = ambCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    brainAmbitionsText:SetPoint("TOPLEFT", ambCard, "TOPLEFT", 10, -28)
    brainAmbitionsText:SetWidth(210)
    brainAmbitionsText:SetJustifyH("LEFT")
    brainAmbitionsText:SetJustifyV("TOP")

    local relCard = CreateInnerCard(parent, 230, 158)
    relCard:SetPoint("TOPLEFT", ambCard, "TOPRIGHT", 8, 0)

    local rTitle = relCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    rTitle:SetPoint("TOPLEFT", relCard, "TOPLEFT", 10, -8)
    rTitle:SetText(COLORS.HEADER .. "Relationships" .. COLORS.RESET)

    brainRelationshipsText = relCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    brainRelationshipsText:SetPoint("TOPLEFT", relCard, "TOPLEFT", 10, -28)
    brainRelationshipsText:SetWidth(210)
    brainRelationshipsText:SetJustifyH("LEFT")
    brainRelationshipsText:SetJustifyV("TOP")

    local learnCard = CreateInnerCard(parent, 232, 158)
    learnCard:SetPoint("TOPLEFT", relCard, "TOPRIGHT", 8, 0)

    local lTitle = learnCard:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    lTitle:SetPoint("TOPLEFT", learnCard, "TOPLEFT", 10, -8)
    lTitle:SetText(COLORS.HEADER .. "Tactical Learning" .. COLORS.RESET)

    brainLearningText = learnCard:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    brainLearningText:SetPoint("TOPLEFT", learnCard, "TOPLEFT", 10, -28)
    brainLearningText:SetWidth(212)
    brainLearningText:SetJustifyH("LEFT")
    brainLearningText:SetJustifyV("TOP")
end

local function CreateMainFrame()
    if mainFrame then return end
    EnsureSavedLogs()

    mainFrame = CreateFrame("Frame", "AzerothFriendAiMmoFrame", UIParent)
    AF_SetSize(mainFrame, 740, 520)
    mainFrame:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
    mainFrame:SetFrameStrata("DIALOG")
    mainFrame:SetMovable(true)
    mainFrame:EnableMouse(true)
    if mainFrame.RegisterForDrag then
        mainFrame:RegisterForDrag("LeftButton")
        mainFrame:SetScript("OnDragStart", function() this:StartMoving() end)
        mainFrame:SetScript("OnDragStop", function() this:StopMovingOrSizing() end)
    end
    ApplySlateBackdrop(mainFrame, true)
    mainFrame:Hide()

    local title = mainFrame:CreateFontString("AzerothFriendAiMmoTitle", "OVERLAY", "GameFontNormalLarge")
    title:SetPoint("TOPLEFT", mainFrame, "TOPLEFT", 16, -12)
    title:SetText(COLORS.HEADER .. "AzerothFriend AI-MMO" .. COLORS.RESET)

    botText = mainFrame:CreateFontString("AzerothFriendAiMmoBotText", "OVERLAY", "GameFontHighlightSmall")
    botText:SetPoint("TOPLEFT", mainFrame, "TOPLEFT", 16, -34)
    botText:SetText(COLORS.LABEL .. "Bot: " .. COLORS.VALUE .. "None" .. COLORS.RESET)

    statusPillText = mainFrame:CreateFontString("AzerothFriendAiMmoStatusPill", "OVERLAY", "GameFontHighlight")
    statusPillText:SetPoint("TOPRIGHT", mainFrame, "TOPRIGHT", -122, -16)
    statusPillText:SetText(COLORS.MUTED .. "[STANDBY]" .. COLORS.RESET)

    local headerRefresh = CreateFrame("Button", "AzerothFriendAiMmoRefreshBtn", mainFrame, "UIPanelButtonTemplate")
    AF_SetSize(headerRefresh, 74, 22)
    headerRefresh:SetPoint("TOPRIGHT", mainFrame, "TOPRIGHT", -38, -12)
    headerRefresh:SetText("Refresh")
    headerRefresh:SetScript("OnClick", function()
        SendSayCmd(".af aimmo status")
        AppendLog("System", "Requested status refresh (.af aimmo status)")
        RefreshAllUI()
    end)

    local closeBtn = CreateFrame("Button", "AzerothFriendAiMmoCloseBtn", mainFrame, "UIPanelCloseButton")
    closeBtn:SetPoint("TOPRIGHT", mainFrame, "TOPRIGHT", -4, -4)
    closeBtn:SetScript("OnClick", function() mainFrame:Hide() end)

    local divider = mainFrame:CreateTexture(nil, "ARTWORK")
    divider:SetHeight(1)
    divider:SetPoint("TOPLEFT", mainFrame, "TOPLEFT", 14, -50)
    divider:SetPoint("TOPRIGHT", mainFrame, "TOPRIGHT", -14, -50)
    divider:SetTexture(0.30, 0.62, 1.00, 0.45)

    for i = 1, table.getn(TAB_DEFS) do
        local def = TAB_DEFS[i]
        local tabKey = def.key
        local btn = CreateFrame("Button", "AzerothFriendAiMmoTab_" .. tabKey, mainFrame, "UIPanelButtonTemplate")
        AF_SetSize(btn, 74, 24)
        btn:SetPoint("TOPLEFT", mainFrame, "TOPLEFT", 16 + ((i - 1) * 79), -58)
        btn:SetText(def.label)
        btn:SetScript("OnClick", function()
            activeTab = tabKey
            RefreshAllUI()
        end)
        tabButtons[tabKey] = btn
    end

    local content = CreateFrame("Frame", "AzerothFriendAiMmoContent", mainFrame)
    content:SetPoint("TOPLEFT", mainFrame, "TOPLEFT", 16, -90)
    content:SetPoint("BOTTOMRIGHT", mainFrame, "BOTTOMRIGHT", -16, 14)

    for i = 1, table.getn(TAB_DEFS) do
        local tabKey = TAB_DEFS[i].key
        local p = CreateFrame("Frame", "AzerothFriendAiMmoPanel_" .. tabKey, content)
        p:SetAllPoints(content)
        p:Hide()
        tabPanels[tabKey] = p
    end

    BuildDrivesTab(tabPanels["drives"])
    BuildFlagsTab(tabPanels["flags"])
    BuildOptionsTab(tabPanels["options"])
    BuildApiTab(tabPanels["api"])
    BuildBehaviorTab(tabPanels["behavior"])
    BuildLogsTab(tabPanels["logs"])
    BuildGatesTab(tabPanels["gates"])
    BuildDiaryTab(tabPanels["diary"])
    BuildBrainTab(tabPanels["brain"])

    RefreshAllUI()
end

function AFShowAiMmo(tabName)
    CreateMainFrame()
    if type(tabName) == "string" and tabName ~= "" then
        local t = string.lower(Trim(tabName))
        if tabPanels[t] then
            activeTab = t
        end
    end
    mainFrame:Show()
    RefreshAllUI()
end

function AFToggleAiMmo()
    CreateMainFrame()
    if mainFrame:IsShown() then
        mainFrame:Hide()
    else
        mainFrame:Show()
        RefreshAllUI()
    end
end

local initFrame = CreateFrame("Frame", "AzerothFriendAiMmoInitFrame")
initFrame:RegisterEvent("ADDON_LOADED")
initFrame:SetScript("OnEvent", function()
    if event == "ADDON_LOADED" and arg1 == "AzerothFriendUI" then
        EnsureSavedLogs()
        CreateMainFrame()
        if initFrame.UnregisterEvent then
            initFrame:UnregisterEvent("ADDON_LOADED")
        end
    end
end)

SLASH_AZEROTHFRIEND_AIMMO1 = "/afai"
SLASH_AZEROTHFRIEND_AIMMO2 = "/afa"
SLASH_AZEROTHFRIEND_AIMMO3 = "/afaimmo"
SlashCmdList["AZEROTHFRIEND_AIMMO"] = function(msg)
    local cmd = string.lower(Trim(msg or ""))
    if cmd == "drives" or cmd == "flags" or cmd == "options" or cmd == "api" or cmd == "behavior" or cmd == "logs" or cmd == "gates" or cmd == "diary" or cmd == "brain" then
        AFShowAiMmo(cmd)
    elseif cmd == "inspector" then
        AFShowAiMmo("brain")
    elseif cmd == "journal" then
        AFShowAiMmo("diary")
    elseif cmd == "llm" then
        AFShowAiMmo("api")
    elseif cmd == "tools" then
        AFShowAiMmo("behavior")
    elseif cmd == "budget" then
        AFShowAiMmo("options")
    elseif cmd == "toggles" then
        AFShowAiMmo("flags")
    elseif cmd == "refresh" then
        CreateMainFrame()
        SendSayCmd(".af aimmo status")
        AppendLog("System", "Requested status refresh (.af aimmo status)")
        RefreshAllUI()
    else
        AFToggleAiMmo()
    end
end
