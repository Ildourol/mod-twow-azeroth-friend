-- ============================================================================
-- AzerothFriendUI - Real-time Autonomous Bot HUD for Turtle WoW 1.18.1
-- Features: Zero-Token Context Inspector, Mindset/Latency Monitor,
--           Token Synergy Telemetry, Remote Control Bar, and Minimap Icon.
-- ============================================================================

local ADDON_NAME = "AzerothFriendUI"
local ADDON_PREFIX = "AZEROTH_FRIEND"
local BotCache
local NativeSendChatMessage = SendChatMessage
local function AF_HasAddonChannel()
    if GetNumRaidMembers and GetNumRaidMembers() > 0 then return true end
    if GetNumPartyMembers and GetNumPartyMembers() > 0 then return true end
    if IsInGuild and IsInGuild() then return true end
    return false
end
local function AF_SendMonitorAddon(payload, silent)
    if not payload or payload == "" then return end
    if type(payload) ~= "string" or payload == "" then return end
    payload = string.gsub(payload, "[\r\n]+", " ")
    if string.len(payload) > 250 then
        payload = string.sub(payload, 1, 250)
    end
    if GetNumRaidMembers and GetNumRaidMembers() > 0 then
        SendAddonMessage("AFUI", payload, "RAID")
    elseif GetNumPartyMembers and GetNumPartyMembers() > 0 then
        SendAddonMessage("AFUI", payload, "PARTY")
    elseif IsInGuild and IsInGuild() then
        SendAddonMessage("AFUI", payload, "GUILD")
    elseif not silent and NativeSendChatMessage then
        local chatCmd = ".azerothfriend monitor " .. string.gsub(payload, "\t", " ")
        if string.len(chatCmd) > 255 then
            chatCmd = string.sub(chatCmd, 1, 255)
        end
        NativeSendChatMessage(chatCmd, "SAY")
    end
end
local function AF_IsValidFriendlyTarget()
    if UnitExists and not UnitExists("target") then return nil end
    local name = UnitName("target")
    local isSelf = (UnitIsUnit and UnitIsUnit("target", "player")) and true or false
    local isEnemy = ((UnitIsFriend and not UnitIsFriend("player", "target")) or (UnitCanAttack and UnitCanAttack("player", "target"))) and true or false
    if not name or not UnitIsPlayer("target") or isSelf or isEnemy or name == "Unknown" or not AF_Match(name, "^[^%s%z%c]+$") then
        return nil
    end
    return name
end
local function IsKnownCompanionName(name)
    if type(name) ~= "string" or name == "" then return false end
    local targetLower = string.lower(name)
    if BotCache and BotCache.name and BotCache.name ~= "" and string.lower(BotCache.name) == targetLower then
        return true
    end
    if M and type(M.bots) == "table" then
        for _, bot in ipairs(M.bots) do
            if bot and bot.name and string.lower(bot.name) == targetLower then
                return true
            end
        end
    end
    return false
end

local function SendChatMessage(message, channel, language, target)
    -- One authoritative route per click. Legacy paired whispers are redundant.
    if channel == "WHISPER" then return end
    if not message or message == "" then return end
    local command, rest
    if AF_Match(message, "^%.af ") then
        command, rest = AF_Match(message, "^%.af (%S+)%s*(.*)$")
    elseif AF_Match(message, "^%.azerothfriend ") then
        command, rest = AF_Match(message, "^%.azerothfriend (%S+)%s*(.*)$")
    else
        return
    end
    command = string.lower(command or "")
    rest = rest or ""
    if command == "action" then
        command = "bot"
    elseif command == "catalog" then
        local sub, cap = AF_Match(rest, "^(%S+)%s*(.*)$")
        sub = string.lower(sub or "")
        if sub == "all" then
            rest = ""
        elseif sub == "describe" then
            rest = AF_Match(cap or "", "^(%S+)") or ""
        end
    end
    if command == "inspect" or command == "sync" or command == "claim" or command == "release" or
       command == "results" or command == "gear" or command == "bags" or
       command == "craftlist" or command == "choices" then
        if rest == "" and BotCache and BotCache.name ~= "" then
            rest = BotCache.name
        end
    elseif BotCache and BotCache.name ~= "" and (
        command == "bot" or command == "autonomy" or command == "autopilot" or
        command == "goal" or command == "mode" or
        command == "run" or command == "suggest"
    ) then
        local first = AF_Match(rest, "^(%S+)")
        local firstLower = first and string.lower(first) or ""
        local isRoleSelector = (command == "run") and first and string.sub(first, 1, 1) == "@"
        local isRunHelp = (command == "run") and (firstLower == "help" or firstLower == "?")
        if not IsKnownCompanionName(first) and not isRoleSelector and not isRunHelp then
            if rest ~= "" then
                rest = BotCache.name .. " " .. rest
            else
                rest = BotCache.name
            end
        end
    end
    if (command == "inspect" or command == "sync") and rest == "" then
        NativeSendChatMessage(".azerothfriend bots", "SAY")
        return
    end
    if (command == "claim" or command == "release") and rest == "" then
        return
    end
    local out = ".azerothfriend " .. command
    if rest ~= "" then
        out = out .. " " .. rest
    end
    out = string.gsub(out, "[\r\n]+", " ")
    if string.len(out) > 255 then
        out = string.sub(out, 1, 255)
    end
    NativeSendChatMessage(out, "SAY")
end

function AF_SendQuietCommand(cmd)
    if type(cmd) ~= "string" then return false end
    local clean = string.gsub(cmd, "[\r\n]+", " ")
    clean = string.gsub(string.gsub(clean, "^%s+", ""), "%s+$", "")
    if clean == "" then return false end
    local strippedAf = AF_Match(clean, "^%.af%s+(.+)$")
    local strippedFull = AF_Match(clean, "^%.azerothfriend%s+(.+)$")
    if strippedAf then
        clean = strippedAf
    elseif strippedFull then
        clean = strippedFull
    end
    clean = string.gsub(string.gsub(clean, "^%s+", ""), "%s+$", "")
    if clean == "" then return false end
    if SendAddonMessage then
        local channel = nil
        if GetNumRaidMembers and GetNumRaidMembers() > 0 then
            channel = "RAID"
        elseif GetNumPartyMembers and GetNumPartyMembers() > 0 then
            channel = "PARTY"
        elseif IsInGuild and IsInGuild() then
            channel = "GUILD"
        end
        if channel then
            local payload = clean
            if string.len(payload) > 250 then
                payload = string.sub(payload, 1, 250)
            end
            SendAddonMessage("AFUI", payload, channel)
            return true
        end
    end
    local chatCmd = ".af " .. string.gsub(clean, "\t", " ")
    if string.len(chatCmd) > 255 then
        chatCmd = string.sub(chatCmd, 1, 255)
    end
    if NativeSendChatMessage then
        NativeSendChatMessage(chatCmd, "SAY")
        return true
    end
    return false
end

-- Color formatting constants (declared before AFRequestSuggestions for lexical scope)
local COLORS = {
    HEADER    = "|cFFFFD700", -- Gold
    GOLD      = "|cFFFFD700", -- Explicit alias used by focus/token highlights
    SUBHEADER = "|cFF00BFFF", -- Deep Sky Blue
    LABEL     = "|cFF66D9EF", -- Light Cyan
    VALUE     = "|cFFFFFFFF", -- Pure White
    SUCCESS   = "|cFF55FF55", -- Soft Green
    WARNING   = "|cFFFFFF00", -- Yellow
    ALERT     = "|cFFFF4444", -- Bright Red
    MUTED     = "|cFF999999", -- Gray
    ORANGE    = "|cFFFFA500", -- Orange
    PURPLE    = "|cFFDA70D6", -- Orchid Purple
    CYAN      = "|cFF00FFFF", -- Cyan
    RESET     = "|r"
}

local AFThinking = { actions = 0, both = 0, short = 0, long = 0 }

-- Forward declaration. AFRequestSuggestions is defined before the BotCache table
-- literal further down this file.
function AFRequestSuggestions(scope)
    scope = (scope and scope ~= "") and string.lower(scope) or "both"
    if scope == "action" then scope = "actions" end
    if scope ~= "both" and scope ~= "short" and scope ~= "long" and scope ~= "actions" then
        scope = "both"
    end
    local botName = BotCache.name
    if not botName or botName == "" then
        print(COLORS.WARNING .. "AzerothFriend: Select a companion first to queue a suggestion request." .. COLORS.RESET)
        return
    end
    SendChatMessage(".azerothfriend suggest " .. botName .. " " .. scope)
end

-- Default Configuration
local DEFAULT_SETTINGS = {
    showMaster = true,
    activeTab = 1, -- 1: Overview, 2: Context, 3: Mindset/Debug, 4: Actions, 5: Bot API, 6: Thoughts, 8: Planner & Travel, 9: Events
    layoutMode = "tabbed", -- "tabbed" or "floating"
    showMinimap = true,
    minimapPos = 200, -- angle in degrees (default 200 matches original autopilot position)
    showState = false,
    showThought = false,
    showActions = false,
    showEnv = false,
    showMemory = false,
    filterChat = true,
    locked = false,
    uiScale = 1.0,
    frames = {},
    feedbackLog = {},
    favorites = {}
}

local MODE_DEFS = {
    {
        key = "combat",
        btn = "AzerothFriendBtnModeCombat",
        label = "Combat",
        color = "|cFFFF4444",
        rgb = { 1, 0.3, 0.3 },
        summary = "Engages aggressive stance: +follow, +grind, +combat, +loot.",
        detail = "Bot follows master, assists on pull, and clears nearby hostiles."
    },
    {
        key = "travel",
        btn = "AzerothFriendBtnModeTravel",
        label = "Travel",
        color = "|cFF00BFFF",
        rgb = { 0.2, 0.8, 1 },
        summary = "Engages traveling stance: +travel, +follow, -stay.",
        detail = "Bot maintains close formation with master and pathfinds along route."
    },
    {
        key = "idle",
        btn = "AzerothFriendBtnModeIdle",
        label = "Idle",
        color = "|cFF55FF55",
        rgb = { 0.3, 1, 0.3 },
        summary = "Engages resting stance: +stay, -follow.",
        detail = "Bot holds position, eats/drinks to recover, and sits/relaxes."
    },
    {
        key = "social",
        btn = "AzerothFriendBtnModeSocial",
        label = "Social",
        color = "|cFFDA70D6",
        rgb = { 0.85, 0.44, 0.84 },
        summary = "Engages social/RPG stance: +rpg, -grind.",
        detail = "Bot interacts with nearby NPCs, vendors, and friendly adventurers."
    },
    {
        key = "automatic",
        btn = "AzerothFriendBtnModeAutomatic",
        label = "Automatic",
        color = "|cFFFFD100",
        rgb = { 1, 0.82, 0 },
        summary = "Server-managed automatic posture selection.",
        detail = "Server picks effective mode (Combat/Travel/Idle/Social) from live state."
    }
}

local function FindModeDef(modeKey)
    local norm = string.lower(tostring(modeKey or ""))
    if norm == "" then return nil end
    for _, def in ipairs(MODE_DEFS) do
        if def.key == norm then
            return def
        end
    end
    return nil
end

local function FormatModeLabel(modeKey, includeColor)
    local norm = string.lower(tostring(modeKey or ""))
    if norm == "" then
        return includeColor and "|cff909090--|r" or "--"
    end
    local def = FindModeDef(norm)
    if def then
        return includeColor and (def.color .. def.label .. COLORS.RESET) or def.label
    end
    local upper = string.upper(norm)
    return includeColor and (COLORS.VALUE .. upper .. COLORS.RESET) or upper
end

local function FormatModeStatusSummary()
    local cfg = string.lower(tostring((BotCache and BotCache.actionMode) or ""))
    local eff = string.lower(tostring((BotCache and BotCache.effectiveMode) or ""))
    local reason = tostring((BotCache and BotCache.modeReason) or "")
    if not BotCache or (BotCache.name or "") == "" or (cfg == "" and eff == "") then
        return "|cff909090Behavior: Automatic (awaiting state)|r"
    end
    local parts = {}
    table.insert(parts, COLORS.LABEL .. "Behavior: " .. COLORS.RESET .. FormatModeLabel(cfg ~= "" and cfg or "automatic", true))
    if eff ~= "" then
        if cfg ~= eff then
            table.insert(parts, COLORS.MUTED .. "-> Effective: " .. COLORS.RESET .. FormatModeLabel(eff, true))
        else
            table.insert(parts, COLORS.MUTED .. "(Effective: " .. COLORS.RESET .. FormatModeLabel(eff, true) .. COLORS.MUTED .. ")" .. COLORS.RESET)
        end
    end
    if reason ~= "" then
        table.insert(parts, COLORS.MUTED .. "| " .. COLORS.VALUE .. reason .. COLORS.RESET)
    end
    return table.concat(parts, " ")
end

local function FormatTokenHeadline()
    local last = BotCache.lastTokens
    return COLORS.LABEL .. "Tokens: " .. COLORS.RESET .. COLORS.VALUE .. tostring(last and last.total or "--") .. COLORS.RESET ..
           COLORS.MUTED .. " | Session: " .. COLORS.RESET .. COLORS.GOLD .. tostring(BotCache.sessionTokens or 0) .. " tok" .. COLORS.RESET
end

local function NormalizeThinkingBracket(val)
    local tc = string.lower(tostring(val or "medium"))
    if tc == "normal" or tc == "" then tc = "medium" end
    if tc ~= "low" and tc ~= "medium" and tc ~= "high" then
        tc = "medium"
    end
    return tc
end

local function UpdateThinkingButton()
    if not AzerothFriendBtnThinking then return end
    local tc = NormalizeThinkingBracket(BotCache and BotCache.thinkingCadence)
    if tc == "low" then
        AzerothFriendBtnThinking:SetText("Think: LOW")
    elseif tc == "high" then
        AzerothFriendBtnThinking:SetText("Think: HIGH")
    else
        AzerothFriendBtnThinking:SetText("Think: MED")
    end
end

-- Live Companion Bot Cache. Assigned to the forward-declared local at the top of
-- the file so AFRequestSuggestions and every other helper share one binding.
BotCache = {
    name = "",
    race = "Unknown",
    class = "Unknown",
    level = 0,
    health = "Unknown",
    power = "Unknown",
    zone = "Unknown",
    subzone = "Unknown",
    coords = "0, 0, 0",
    combat = "NOT IN COMBAT",
    target = "None",
    -- Context
    ilvl = 0,
    freeBags = 0,
    totalBags = 0,
    waterCount = 0,
    foodCount = 0,
    potionsCount = 0,
    activeQuests = {},
    combatSpells = {},
    combatStrategies = {},
    nonCombatStrategies = {},
    outdoors = "Yes",
    inInn = "No",
    resting = "No",
    swimming = "No",
    mounted = "No",
    masterName = "None",
    masterDist = 0,
    masterHP = 100,
    masterCombat = "Out of Combat",
    masterTarget = "None",
    masterTargetHP = 0,
    masterTargetEnemy = "None",
    masterCasting = "None",
    -- Mindset & Debug
    mindset = "IDLE",
    actionMode = "",
    effectiveMode = "",
    modeReason = "",
    claimed = "RELEASED",
    bridgeEnabled = true,
    thinkingCadence = "medium",
    commitmentWindow = "15s",
    commitmentRemaining = 0,
    tokensSaved = 0,
    coProcessed = 0,
    sensoryReused = 0,
    -- RAM-first diagnostics (server-broadcast values, never computed locally)
    transport = "UNKNOWN",
    transportSession = "",
    transportFrames = 0,
    transportRefreshes = 0,
    cacheAge = 0,
    contextTokens = 0,
    contextCeiling = 0,
    ramBytes = 0,
    ramCachedBots = 0,
    summaryAge = 0,
    rolloutStage = 0,
    sqlCompat = "OFF",
    diagNote = "",
    preflightStatus = "",
    preflightWarnings = nil,
    preflightFailures = nil,
    preflightDetail = "",
    lastActionError = "",
    lastActionErrorTime = "",
    errorCount = 0,
    lastCommandNotice = "",
    lastCommandNoticeTime = "",
    commandHistory = {},
    lastEmoteTimes = {},
    activeAction = "None",
    actionStatus = "IDLE",
    actionStep = "0 of 1",
    movementTarget = "None",
    nextAction = "None",
    actionParams = "{}",
    actionResult = "",
    actionError = "",
    lastQueuedActions = "",
    lastThoughtPlanId = "",
    actionVerified = "pending",
    actionAuthority = "unknown",
    actionBinding = "unknown",
    actionNativeBinding = "none",
    actionCompletion = "unknown",
    outcomeCode = "",
    planEvents = {},
    lastPlanEventSeq = 0,
    -- Playerbot Semantic Bot API v1 (all values are server-broadcast)
    apiVersion = 0,
    capabilityRevision = 0,
    apiExecution = "UNKNOWN",
    apiOwnerTier = "UNKNOWN",
    apiRawPassthrough = "UNKNOWN",
    apiNativeDiscovery = "UNKNOWN",
    apiCuratedCount = 0,
    apiAutonomousCount = 0,
    apiOwnerCount = 0,
    apiGmCount = 0,
    apiCatalog = {},
    apiCatalogLoaded = false,
    apiCatalogFilter = "all",
    apiCatalogTruncated = false,
    apiContract = {},
    apiError = "",
    catalogSilenceUntil = 0,
    -- Thoughts & Memory
    thought = "Awaiting companion guidance...",
    speech = "",
    deepReasoning = "",
    model = "Default",
    tokenUsage = "None",
    sessionTokens = 0,
    sessionCalls = 0,
    activityLevel = "NORMAL",
    activityReason = "Normal activity rate",
    callTimestamps = {},
    errorHistory = {},
    planId = "None",
    triggerEvent = "None",
    memories = {},
    memorySummary = "",
    heardLog = {},
    thoughtHistory = {},
    surroundings = {},
    suggestedActions = "",
    nextPrompt = "",
    nextCommands = "",
    standingDirective = "",
    actionSummary = "",
    longTermGoal = "",
    currentGoal = "",
    goalStatus = "paused",
    autonomyEnabled = false,
    -- Fast Brain, Ownership & Failure Holds ([FRIEND_BRAIN])
    brainOwner = "None",
    brainOwnerReason = "",
    brainTicks = 0,
    brainActions = 0,
    brainNoMove = false,
    brainLastBand = "Idle(0)",
    brainLastAction = "none",
    brainLastOutcome = "idle",
    brainLastReason = "",
    brainHolds = "none",
    -- Live Strategies & Consensus ([FRIEND_STRATS])
    stratsCombat = "",
    stratsNonCombat = "",
    stratsReact = "",
    -- Prompt & Response Trace ([FRIEND_TRACE])
    traceBracket = "",
    traceTokens = 0,
    traceSteps = "",
    traceRejected = "",
    traceResponse = "",
    -- Gear Upgrade Hints ([FRIEND_GEAR])
    gearUpgrades = "",
}

-- Forward declarations used by telemetry handlers and UI callbacks.
local DefaultBotCache = AF_CopyTable(BotCache)
local CompanionCaches = {}
local RefreshMasterTab
local RequestRefresh
local HandleInterceptedActionError
local RefreshBotApiPanel

-- Real-time dialogue tracker (Master, NPCs, other bots)

-- MultiBotBridge / AI addons talk in machine tokens over public chat. Those frames
-- are transport, not conversation, and must never reach the thoughts feed.
local PROTOCOL_TOKENS = {
    "mbot", "aio\t", "caps-", "caps_", "hello-aok", "roster:", "pong ", "dialog "
}

local function IsProtocolChat(text, sender)
    local who = string.lower(sender or "")
    if AF_Match(who, "^%s*mbot") or AF_Match(who, "^%s*aio") then return true end
    local body = string.lower(text or "")
    for _, token in ipairs(PROTOCOL_TOKENS) do
        if string.find(body, token, 1, true) then return true end
    end
    return false
end

local BOT_COMMAND_ACKS = {
    ["following"] = true,
    ["staying"] = true,
    ["holding"] = true,
    ["fleeing"] = true,
    ["attacking"] = true,
    ["drinking"] = true,
    ["eating"] = true,
    ["looting"] = true,
    ["casting"] = true,
    ["moving to"] = true,
    ["resting"] = true,
    ["ready"] = true,
    ["waiting"] = true,
}

local function IsBotAckText(text)
    if not text then return false end
    local lower = string.gsub(string.gsub(string.lower(text), "^%s+", ""), "%s+$", "")
    lower = string.gsub(lower, "[%p%s]+$", "")
    if BOT_COMMAND_ACKS[lower] then return true end
    for ack, _ in pairs(BOT_COMMAND_ACKS) do
        if string.find(lower, "^" .. ack) then
            return true
        end
    end
    return false
end

local recentChatTimestamps = {}
local function RecordChat(sender, channel, text)
    if not text or text == "" then return end
    if not sender or sender == "" or sender == "Unknown" then
        sender = (UnitName and UnitName("player")) or (BotCache and BotCache.name ~= "" and BotCache.name) or "Player"
    end
    local cleanSender = AF_Match(sender, "^([^%-]+)") or sender

    -- Real chat lines are capped at 255 characters by the client, a speaker name at
    -- 12. Anything larger, or packed with separators/quotes/newlines, is another
    -- addon's data payload (localisation tables, protocol frames) - not speech the
    -- companion should be shown as having overheard.
    if string.len(cleanSender) > 24 then return end
    if string.len(text) > 255 then return end
    if string.find(text, "\n") then return end

    -- Normalize text for deduplication
    local cleanText = string.gsub(string.gsub(text, "^%s+", ""), "%s+$", "")
    -- Extract underlying message if prefixed like "[PARTY] Master: text"
    local rawText = AF_Match(cleanText, "^%[[^%]]+%]%s*[^:]+:%s*(.+)$") or cleanText

    local now = GetTime()
    -- Expire rolling window cache older than 15 seconds
    for k, t in pairs(recentChatTimestamps) do
        if (now - t) > 15 then
            recentChatTimestamps[k] = nil
        end
    end

    local dedupKey = string.lower(channel or "say") .. ":" .. string.lower(cleanSender) .. ":" .. string.lower(rawText)
    if recentChatTimestamps[dedupKey] and (now - recentChatTimestamps[dedupKey]) < 1.0 then
        return
    end
    recentChatTimestamps[dedupKey] = now

    if IsProtocolChat(cleanText, cleanSender) then
        return
    end

    if HandleInterceptedActionError and (HandleInterceptedActionError(cleanText) or HandleInterceptedActionError(rawText)) then
        return
    end

    local isAck = false
    local isBotSender = (BotCache.name and string.lower(cleanSender) == string.lower(BotCache.name))
    if isBotSender or IsBotAckText(rawText) then
        if IsBotAckText(rawText) then
            isAck = true
            channel = "ack"
        end
    end

    local timestamp = date("%H:%M:%S")
    table.insert(BotCache.heardLog, {
        time = timestamp,
        sender = cleanSender,
        channel = channel or "say",
        text = cleanText,
        isAck = isAck
    })
    if table.getn(BotCache.heardLog) > 16 then
        table.remove(BotCache.heardLog, 1)
    end
    if RequestRefresh then
        RequestRefresh()
    end
end

-- Get character specific settings from SavedVariables
local function GetSettings()
    local playerName = UnitName("player") or "Default"
    if not AzerothFriendUIDB then
        AzerothFriendUIDB = {}
    end
    if not AzerothFriendUIDB.characters then
        AzerothFriendUIDB.characters = {}
    end
    if not AzerothFriendUIDB.characters[playerName] then
        AzerothFriendUIDB.characters[playerName] = AF_CopyTable(DEFAULT_SETTINGS)
    else
        local s = AzerothFriendUIDB.characters[playerName]
        for k, v in pairs(DEFAULT_SETTINGS) do
            if s[k] == nil then
                s[k] = AF_CopyTable(v)
            end
        end
        if s.activeTab == 7 then
            s.activeTab = 8
        end
    end
    return AzerothFriendUIDB.characters[playerName]
end

-- Save frame position and dimensions
local function SaveFramePosition(frame)
    if not frame or not frame:GetName() then return end
    local settings = GetSettings()
    local point, _, relPoint, x, y = frame:GetPoint()
    local width, height = frame:GetWidth(), frame:GetHeight()
    settings.frames[frame:GetName()] = {
        point = point,
        relPoint = relPoint,
        x = x,
        y = y,
        width = width,
        height = height
    }
end

-- Restore frame position and dimensions
local function RestoreFramePosition(frame)
    if not frame or not frame:GetName() then return end
    local settings = GetSettings()
    local pos = settings.frames[frame:GetName()]
    if pos then
        frame:ClearAllPoints()
        frame:SetPoint(pos.point, UIParent, pos.relPoint, pos.x, pos.y)
        if pos.width and pos.height then
            AF_SetSize(frame, pos.width, pos.height)
        end
    end
end

-- ----------------------------------------------------------------------------
-- Monitor Subsystem: Roster, Live Diagnostic Streaming & Farsight Camera
-- ----------------------------------------------------------------------------

local CLASS_FILES = {
    [1] = "WARRIOR", [2] = "PALADIN", [3] = "HUNTER", [4] = "ROGUE", [5] = "PRIEST",
    [6] = "DEATHKNIGHT", [7] = "SHAMAN", [8] = "MAGE", [9] = "WARLOCK", [11] = "DRUID",
}

local CLASS_ICONS = "Interface\\Glues\\CharacterCreate\\UI-CharacterCreate-Classes"
local CLASS_COORDS = {
    WARRIOR     = { 0, 0.25, 0, 0.25 },
    MAGE        = { 0.25, 0.49609375, 0, 0.25 },
    ROGUE       = { 0.49609375, 0.7421875, 0, 0.25 },
    DRUID       = { 0.7421875, 0.98828125, 0, 0.25 },
    HUNTER      = { 0, 0.25, 0.25, 0.5 },
    SHAMAN      = { 0.25, 0.49609375, 0.25, 0.5 },
    PRIEST      = { 0.49609375, 0.7421875, 0.25, 0.5 },
    WARLOCK     = { 0.7421875, 0.98828125, 0.25, 0.5 },
    PALADIN     = { 0, 0.25, 0.5, 0.75 },
    DEATHKNIGHT = { 0.25, 0.49609375, 0.5, 0.75 },
}

local STATE_COLORS = {
    ["fighting"]             = "ff4040",
    ["dead"]                 = "a0a0a0",
    ["corpse run"]           = "a0a0a0",
    ["travelling"]           = "40c0ff",
    ["flying"]               = "40c0ff",
    ["aboard"]               = "40c0ff",
    ["waiting on the model"] = "ffd040",
    ["idle"]                 = "ff9040",
}

local TIER_COLORS = {
    enrolled   = "60e060",
    owned      = "ffd040",
    foreground = "60e060",
    background = "60a0ff",
    dormant    = "909090",
}

local CHIPS = {
    { key = "fighting", label = "Fighting", color = "ff4040", states = { ["fighting"] = true } },
    { key = "moving",   label = "Moving",   color = "40c0ff", states = { ["travelling"] = true, ["flying"] = true, ["aboard"] = true } },
    { key = "waiting",  label = "Waiting",  color = "ffd040", states = { ["waiting on the model"] = true } },
    { key = "idle",     label = "Idle",     color = "ff9040", states = { ["idle"] = true, ["dead"] = true, ["corpse run"] = true } },
}

local C_THEME = {
    window       = { 0.06, 0.07, 0.10 },
    windowAlpha  = 0.62,
    bar          = { 0.08, 0.10, 0.14 },
    barAlpha     = 0.66,
    side         = { 0.07, 0.08, 0.12 },
    sideAlpha    = 0.54,
    content      = { 0.05, 0.06, 0.09 },
    contentAlpha = 0.52,
    line         = { 0.38, 0.44, 0.55 },
    lineAlpha    = 0.85,
    accent       = { 0.30, 0.62, 1.00 },
}

local SIDEBAR_WIDTH_DEFAULT = 272
local SIDEBAR_WIDTH_EXPANDED = 430

local M = {
    bots        = {},     -- list of { guid, name, level, class, zone, tier, state, doing }
    incoming    = nil,
    selected    = nil,    -- guid string
    pending     = nil,
    waiting     = false,
    askedAt     = 0,
    pageAt      = 0,
    listAt      = 0,
    helloAt     = 0,
    plain       = false,
    autoRefresh = true,
    watching    = nil,
    watchNote   = "",
    allowed     = false,
    active      = false,
    rosterKnown = false,
    lastError   = nil,
    offReasons  = {},
    filter      = "",
    chip        = nil,
    pages       = {
        [1] = "overview",
        [8] = "planner",
        [9] = "events",
    },
    pageLines   = {},
    pageText    = "",
    pageData    = {},
}

StaticPopupDialogs["AZEROTHFRIEND_TURN_OFF"] = {
    text = "Take %s off autopilot?\n\nIts strategies go back to what it had before autopilot, and the LLM stops giving it orders.",
    button1 = YES,
    button2 = NO,
    OnAccept = function(a1, a2)
        local parentData = (this and this.GetParent and this:GetParent() and this:GetParent().data) or nil
        local name = (type(a1) == "string" and a1) or (type(a2) == "string" and a2) or (type(a1) == "table" and a1.data) or (type(parentData) == "string" and parentData) or ""
        if name ~= "" then
            M.requestedBotName = nil
            M.requestedBotUntil = 0
            AF_SendMonitorAddon("CMD\toff\t" .. name)
            M.listAt = 0
        end
    end,
    timeout = 0,
    whileDead = 1,
    hideOnEscape = 1,
}
StaticPopupDialogs["OLLAMAMONITOR_TURN_OFF"] = StaticPopupDialogs["AZEROTHFRIEND_TURN_OFF"]

local function SplitTabs(text)
    local out, from = {}, 1
    while true do
        local at = string.find(text, "\t", from, true)
        if not at then
            table.insert(out, string.sub(text, from))
            return out
        end
        table.insert(out, string.sub(text, from, at - 1))
        from = at + 1
    end
end

local function BotByGuid(guid)
    if not guid then return nil end
    local sGuid = tostring(guid)
    for _, b in ipairs(M.bots) do
        if tostring(b.guid) == sGuid then return b end
    end
    if not M.rosterKnown and BotCache and (tostring(BotCache.guid) == sGuid or sGuid == "companion" or (BotCache.name and sGuid == tostring(BotCache.name))) then
        local cId = 1
        for id, f in pairs(CLASS_FILES) do
            if f == BotCache.class or f == BotCache.playerbotClass then
                cId = id
                break
            end
        end
        return {
            guid = BotCache.guid or "companion",
            name = BotCache.name or "Companion",
            level = tonumber(BotCache.level) or 80,
            class = cId,
            zone = BotCache.zone or "Nearby",
            state = (BotCache.autonomyEnabled or (AFGetGoalState and AFGetGoalState() and AFGetGoalState().enabled)) and "active" or "idle",
            doing = (BotCache.activeAction and BotCache.activeAction ~= "None") and BotCache.activeAction or (BotCache.thought and BotCache.thought ~= "" and BotCache.thought) or "Ready",
            tier = "companion",
        }
    end
    return nil
end

local function SelectedBot()
    return M.selected and BotByGuid(M.selected)
end

local function ClassColor(class)
    local c = RAID_CLASS_COLORS[CLASS_FILES[class] or ""]
    if not c then return "ffffff" end
    return string.format("%02x%02x%02x", c.r * 255, c.g * 255, c.b * 255)
end

local function ClassName(class)
    local file = CLASS_FILES[class]
    if not file then return "" end
    return (LOCALIZED_CLASS_NAMES_MALE and LOCALIZED_CLASS_NAMES_MALE[file]) or file
end

local function SetClassIcon(tex, class)
    local coords = CLASS_COORDS[CLASS_FILES[class] or ""]
    if coords then
        tex:SetTexture(CLASS_ICONS)
        tex:SetTexCoord(coords[1], coords[2], coords[3], coords[4])
    else
        tex:SetTexture("Interface\\Icons\\INV_Misc_QuestionMark")
        tex:SetTexCoord(0.08, 0.92, 0.08, 0.92)
    end
end

local function HexColor(hex)
    if not hex or string.len(hex) < 6 then return 1, 1, 1 end
    return tonumber(string.sub(hex, 1, 2), 16) / 255, tonumber(string.sub(hex, 3, 4), 16) / 255,
        tonumber(string.sub(hex, 5, 6), 16) / 255
end

local function FlatBackdrop(f, fill, alpha, border, borderAlpha)
    if not f then return end
    f:SetBackdrop({
        bgFile = "Interface\\Buttons\\WHITE8X8",
        edgeFile = "Interface\\Buttons\\WHITE8X8",
        edgeSize = 1,
        insets = { left = 0, right = 0, top = 0, bottom = 0 }
    })
    f:SetBackdropColor(fill[1], fill[2], fill[3], alpha or 0.62)
    local b = border or C_THEME.line
    f:SetBackdropBorderColor(b[1], b[2], b[3], borderAlpha or C_THEME.lineAlpha or 0.85)
end

local function SlatePanelBackdrop(f, fill, alpha, border, borderAlpha)
    if not f then return end
    f:SetBackdrop({
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true,
        tileSize = 10,
        edgeSize = 10,
        insets = { left = 2, right = 2, top = 2, bottom = 2 }
    })
    local c = fill or C_THEME.side
    f:SetBackdropColor(c[1], c[2], c[3], alpha or C_THEME.sideAlpha or 0.54)
    local b = border or C_THEME.line
    f:SetBackdropBorderColor(b[1], b[2], b[3], borderAlpha or C_THEME.lineAlpha or 0.85)
end

local function AddAccentDivider(parent, r, g, b, a)
    if not parent then return nil end
    local div = parent:CreateTexture(nil, "ARTWORK")
    div:SetHeight(1)
    div:SetTexture(r or C_THEME.accent[1], g or C_THEME.accent[2], b or C_THEME.accent[3], a or 0.45)
    return div
end

local function ApplySlateWindowStyle(frame, titleBar)
    if not frame then return end
    if frame.SetBackdropColor then
        frame:SetBackdropColor(C_THEME.window[1], C_THEME.window[2], C_THEME.window[3], C_THEME.windowAlpha)
    end
    if frame.SetBackdropBorderColor then
        frame:SetBackdropBorderColor(C_THEME.line[1], C_THEME.line[2], C_THEME.line[3], C_THEME.lineAlpha)
    end
    if titleBar then
        if titleBar.SetBackdropColor then
            titleBar:SetBackdropColor(C_THEME.bar[1], C_THEME.bar[2], C_THEME.bar[3], C_THEME.barAlpha)
        end
        if not titleBar.__afDivider then
            local div = AddAccentDivider(titleBar, C_THEME.accent[1], C_THEME.accent[2], C_THEME.accent[3], 0.45)
            if div then
                div:SetPoint("BOTTOMLEFT", titleBar, "BOTTOMLEFT", 2, 0)
                div:SetPoint("BOTTOMRIGHT", titleBar, "BOTTOMRIGHT", -2, 0)
                titleBar.__afDivider = div
            end
        end
    end
end

local function SetEnabled(button, on)
    if not button then return end
    if on then button:Enable() else button:Disable() end
end

local function Placeholder(box, hint)
    if not box then return end
    local fs = box:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    fs:SetPoint("LEFT", 4, 0)
    fs:SetText(hint)
    box.hint = fs
    local function Update()
        if (box:GetText() or "") == "" and not box.focused then fs:Show() else fs:Hide() end
    end
    AF_HookScript(box, "OnEditFocusGained", function() box.focused = true; Update() end)
    AF_HookScript(box, "OnEditFocusLost", function() box.focused = false; Update() end)
    AF_HookScript(box, "OnTextChanged", Update)
    box.UpdateHint = Update
    Update()
end

local function IsTooltipOwnedBy(owner)
    if not GameTooltip or not owner then return false end
    if GameTooltip.IsOwned then
        return GameTooltip:IsOwned(owner) and true or false
    end
    if GameTooltip.GetOwner then
        return GameTooltip:GetOwner() == owner
    end
    return false
end

local function HideOwnedTooltip(owner)
    if not GameTooltip then return end
    if owner then
        if IsTooltipOwnedBy(owner) then
            GameTooltip:Hide()
        end
    else
        GameTooltip:Hide()
    end
end

local function Tooltip(widget, title, body)
    if not widget then return end
    widget:SetScript("OnEnter", function()
        local self = this or widget
        if not self or not GameTooltip then return end
        GameTooltip:SetOwner(self, "ANCHOR_TOP")
        GameTooltip:AddLine(title, 1, 1, 1)
        if body then GameTooltip:AddLine(body, 0.8, 0.8, 0.8, true) end
        GameTooltip:Show()
    end)
    widget:SetScript("OnLeave", function() HideOwnedTooltip(this or widget) end)
end

local chips = {}
local rows = {}
local listScroll
local countText
local refreshButton
local listEmpty
local serverPill, serverPillText
local cardIcon, cardName, cardSub, cardDoing, statePill, statePillText, tierText
local cardHpBar, cardMpBar, cardVitalsText, cardRoleText
local RefreshPartyPanel
local sidebarToggleBtn, modeStatusPanel, sidebarTopDivider, sidebarBotDivider
local ApplyMasterLayout
local followButton, gotoButton, replanButton, statusButton
local modeStatusText
local cameraDot, cameraText, sayBox, sendButton, autoCheck, plainCheck, updatedText
local RefreshRosterList
local UpdateBotCard
local UpdateFooterCamera
local UpdateServerState
local SelectBot
local OnMonitorMessage

local function FormatServerPageText(lines)
    if not lines or table.getn(lines) == 0 then return "|cff909090(no server telemetry data)|r" end
    local out = {}
    for _, line in ipairs(lines) do
        if M.plain then
            table.insert(out, string.gsub(string.gsub(line, "|c%x%x%x%x%x%x%x%x", ""), "|r", ""))
        else
            if string.sub(line, 1, 2) == "# " then
                if table.getn(out) > 0 then table.insert(out, "") end
                table.insert(out, "|cffffd100" .. string.upper(string.sub(line, 3)) .. "|r")
            else
                local key, rest = AF_Match(line, "^(%s*[%w%s'%-%.%(%)]-):( .*)$")
                if key and string.len(key) <= 40 then
                    local lower = string.lower(line)
                    local valueColor = ""
                    if string.find(lower, "fail", 1, true) or string.find(lower, "stuck", 1, true) or
                       string.find(lower, "error", 1, true) or string.find(lower, "dropped", 1, true) or
                       string.find(lower, "idle:", 1, true) then
                        valueColor = "|cffff6060"
                    end
                    table.insert(out, "|cff80b8ff" .. key .. ":|r" .. valueColor .. rest .. (valueColor ~= "" and "|r" or ""))
                elseif string.find(string.lower(line), "error", 1, true) or string.find(string.lower(line), "fail", 1, true) then
                    table.insert(out, COLORS.ALERT .. line .. COLORS.RESET)
                else
                    table.insert(out, COLORS.VALUE .. line .. COLORS.RESET)
                end
            end
        end
    end
    return table.concat(out, "\n")
end

local function VisibleBots()
    local list = {}
    local filter = string.gsub(string.gsub(string.lower(M.filter or ""), "^%s+", ""), "%s+$", "")
    for _, b in ipairs(M.bots) do
        local matchChip = true
        if M.chip then
            for _, chip in ipairs(CHIPS) do
                if chip.key == M.chip then
                    matchChip = chip.states[b.state] or false
                    break
                end
            end
        end
        local matchFilter = true
        if filter ~= "" then
            local n = string.lower(b.name or "")
            local z = string.lower(tostring(b.zone) or "")
            local d = string.lower(b.doing or "")
            local s = string.lower(b.state or "")
            matchFilter = (string.find(n, filter, 1, true) or string.find(z, filter, 1, true) or string.find(d, filter, 1, true) or string.find(s, filter, 1, true)) ~= nil
        end
        if matchChip and matchFilter then
            table.insert(list, b)
        end
    end
    if not M.rosterKnown and table.getn(M.bots) == 0 and filter == "" and not M.chip and BotCache and BotCache.name and BotCache.name ~= "" then
        local cId = 1
        for id, f in pairs(CLASS_FILES) do
            if f == BotCache.class or f == BotCache.playerbotClass then
                cId = id
                break
            end
        end
        table.insert(list, {
            guid = BotCache.guid or "companion",
            name = BotCache.name,
            level = tonumber(BotCache.level) or 80,
            class = cId,
            zone = BotCache.zone or "Nearby",
            state = (BotCache.autonomyEnabled or (AFGetGoalState and AFGetGoalState() and AFGetGoalState().enabled)) and "active" or "idle",
            doing = (BotCache.activeAction and BotCache.activeAction ~= "None") and BotCache.activeAction or (BotCache.thought and BotCache.thought ~= "" and BotCache.thought) or "Ready",
            tier = "companion",
        })
    end
    return list
end

local function UpdateChips()
    if not chips or table.getn(chips) == 0 then return end
    local counts = {}
    for _, chip in ipairs(CHIPS) do counts[chip.key] = 0 end
    for _, b in ipairs(M.bots) do
        for _, chip in ipairs(CHIPS) do
            if chip.states[b.state] then counts[chip.key] = counts[chip.key] + 1 end
        end
    end
    for _, c in ipairs(chips) do
        local chip = c.chip
        local on = (M.chip == chip.key)
        local r, g, b = HexColor(chip.color)
        if on then
            FlatBackdrop(c, { r * 0.3, g * 0.3, b * 0.3 }, 0.62, { r, g, b }, 0.90)
        else
            FlatBackdrop(c, C_THEME.window, 0.50, C_THEME.line, 0.70)
        end
        c.text:SetText(string.format("|cff%s%d|r %s", chip.color, counts[chip.key] or 0, chip.label))
    end
end

local function FindUnitForBotName(botName)
    if not botName or botName == "" then return nil end
    local lower = string.lower(botName)
    if GetNumRaidMembers and GetNumRaidMembers() > 0 then
        for i = 1, GetNumRaidMembers() do
            local unit = "raid" .. i
            local uname = UnitName and UnitName(unit)
            if uname and string.lower(uname) == lower then return unit end
        end
    elseif GetNumPartyMembers and GetNumPartyMembers() > 0 then
        for i = 1, GetNumPartyMembers() do
            local unit = "party" .. i
            local uname = UnitName and UnitName(unit)
            if uname and string.lower(uname) == lower then return unit end
        end
    end
    return nil
end

local function ParsePercentFromText(raw)
    if type(raw) ~= "string" or raw == "" then return nil end
    local cur, maxv = AF_Match(raw, "(%d+)%s*/%s*(%d+)")
    if cur and maxv and tonumber(maxv) and tonumber(maxv) > 0 then
        return math.floor((tonumber(cur) / tonumber(maxv)) * 100 + 0.5)
    end
    local pct = AF_Match(raw, "(%d+)%%")
    if pct then return tonumber(pct) end
    return nil
end

local function GetBotRoleInfo(b)
    if not b then return "DPS", "ff8844" end
    local cache = (SelectedBot() == b) and BotCache or (CompanionCaches[b.name] or nil)
    local hasStrat = function(list, key)
        if type(list) ~= "table" then return false end
        for i = 1, table.getn(list) do
            if string.find(string.lower(tostring(list[i] or "")), key, 1, true) then
                return true
            end
        end
        return false
    end
    if cache then
        if hasStrat(cache.combatStrategies, "tank") or hasStrat(cache.nonCombatStrategies, "tank") then
            return "TANK", "4da6ff"
        end
        if hasStrat(cache.combatStrategies, "heal") or hasStrat(cache.nonCombatStrategies, "heal") then
            return "HEAL", "44dd66"
        end
        if hasStrat(cache.combatStrategies, "ranged") then
            return "RANGED", "ff9944"
        end
        if hasStrat(cache.combatStrategies, "melee") then
            return "MELEE", "ff6644"
        end
    end
    local cls = tonumber(b.class) or 0
    if cls == 1 then return "TANK", "4da6ff" end
    if cls == 2 or cls == 5 or cls == 7 or cls == 11 then return "HEAL", "44dd66" end
    if cls == 3 or cls == 8 or cls == 9 then return "RANGED", "ff9944" end
    return "MELEE", "ff6644"
end

local function GetBotVitals(b)
    if not b then return nil, nil, false end
    local unit = FindUnitForBotName(b.name)
    if unit and UnitHealth and UnitHealthMax then
        local hpMax = UnitHealthMax(unit) or 0
        local hpPct = (hpMax > 0) and math.floor((UnitHealth(unit) / hpMax) * 100 + 0.5) or nil
        local mpMax = UnitManaMax and UnitManaMax(unit) or 0
        local pType = UnitPowerType and UnitPowerType(unit) or 0
        local usesMana = (pType == 0 and mpMax > 0)
        local mpPct = usesMana and math.floor((UnitMana(unit) / mpMax) * 100 + 0.5) or nil
        return hpPct, mpPct, usesMana
    end
    local cache = (SelectedBot() == b) and BotCache or (CompanionCaches[b.name] or nil)
    if cache then
        local hpPct = ParsePercentFromText(cache.health)
        local mpPct = ParsePercentFromText(cache.power)
        return hpPct, mpPct, (mpPct ~= nil)
    end
    return nil, nil, false
end

RefreshRosterList = function()
    if not listScroll then return end
    local list = VisibleBots()
    local ROWS = 14
    local ROW_HEIGHT = 34
    local fit = ROWS
    FauxScrollFrame_Update(listScroll, table.getn(list), fit, ROW_HEIGHT)
    local offset = FauxScrollFrame_GetOffset(listScroll)
    for i = 1, ROWS do
        local row = rows[i]
        local b = (i <= fit) and list[offset + i] or nil
        if b then
            row.guid = b.guid
            SetClassIcon(row.icon, b.class)
            local roleTag, roleCol = GetBotRoleInfo(b)
            local shortRole = string.sub(roleTag, 1, 1)
            row.name:SetText(string.format("|cff%s[%s]|r |cff%s%s|r", roleCol, shortRole, ClassColor(b.class), b.name))
            row.level:SetText(b.level)
            local r, g, bColor = HexColor(STATE_COLORS[b.state] or "c0c0c0")
            row.dot:SetVertexColor(r, g, bColor)
            local hpPct, mpPct, usesMana = GetBotVitals(b)
            local vitalStr = ""
            if hpPct ~= nil then
                vitalStr = string.format(" |cff44dd66%d%%|r", hpPct)
                if usesMana and mpPct ~= nil then
                    vitalStr = vitalStr .. string.format("/|cff4da6ff%d%%|r", mpPct)
                end
            end
            row.sub:SetText(string.format("|cff%s%s|r%s%s", STATE_COLORS[b.state] or "c0c0c0", b.state, vitalStr,
                (b.doing ~= "") and ("  |cff808080" .. b.doing .. "|r") or ""))
            if tostring(b.guid) == tostring(M.selected) then
                row.sel:Show()
                row.bar:Show()
            else
                row.sel:Hide()
                row.bar:Hide()
            end
            row:Show()
        else
            HideOwnedTooltip(row)
            row.guid = nil
            row:Hide()
        end
    end

    if table.getn(list) == 0 then
        if listEmpty then
            listEmpty:SetText(M.allowed
                and "No owned bots found in world.\n\n|cff909090Summon an owned bot or press Sync.|r"
                or ("|cff909090" .. (M.denied or "Connecting to companion monitor...") .. "|r"))
            listEmpty:Show()
        end
    else
        if listEmpty then listEmpty:Hide() end
    end

    if countText then
        countText:SetText(table.getn(list) .. " bot" .. (table.getn(list) == 1 and "" or "s"))
    end
    UpdateChips()
end

local function IsBotEnrolled(b)
    if not b then return false end
    return b.tier == "enrolled" or b.tier == "foreground" or b.tier == "background"
end

local function IsCompanionFullAutomation()
    if BotCache and BotCache.controlPending == "automatic" then return true end
    if BotCache and BotCache.controlPending == "manual" then return false end
    local goal = AFGetGoalState and AFGetGoalState()
    local enabled = BotCache and BotCache.autonomyEnabled
    if not enabled and goal then enabled = goal.enabled end
    return (enabled and BotCache.claimed ~= "CLAIMED" and (BotCache.actionMode == "automatic" or BotCache.actionMode == nil or BotCache.actionMode == "")) and true or false
end

UpdateBotCard = function()
    local b = SelectedBot()
    if AzerothFriendBtnControl then
        local automatic = IsCompanionFullAutomation()
        AzerothFriendBtnControl:SetText(automatic and "Take Manual Control" or "Resume Full Automation")
        if automatic and AzerothFriendBtnControl.LockHighlight then
            AzerothFriendBtnControl:LockHighlight()
        elseif AzerothFriendBtnControl.UnlockHighlight then
            AzerothFriendBtnControl:UnlockHighlight()
        end
        SetEnabled(AzerothFriendBtnControl, b ~= nil)
    end

    local hasRealGuid = (b ~= nil and tonumber(M.selected) ~= nil)
    if followButton then SetEnabled(followButton, hasRealGuid or M.watching ~= nil) end
    if gotoButton then SetEnabled(gotoButton, hasRealGuid) end
    if replanButton then SetEnabled(replanButton, b ~= nil) end
    if statusButton then SetEnabled(statusButton, b ~= nil) end
    if sendButton then SetEnabled(sendButton, b ~= nil) end
    if sayBox and sayBox.hint then
        sayBox.hint:SetText(b and ("Whisper " .. b.name) or "Select a bot to whisper")
        if sayBox.UpdateHint then sayBox:UpdateHint() end
    end

    if b then
        SetClassIcon(cardIcon, b.class)
        local roleTag, roleCol = GetBotRoleInfo(b)
        cardName:SetText(string.format("|cff%s%s|r", ClassColor(b.class), b.name))
        if cardRoleText then
            cardRoleText:SetText(string.format("|cff%s[%s]|r", roleCol, roleTag))
        end
        cardSub:SetText(string.format("Level %d %s  |cff606060|||r  %s", b.level, ClassName(b.class), b.zone))
        cardDoing:SetText((b.doing ~= "") and b.doing or "|cff808080no current task|r")
        local hpPct, mpPct, usesMana = GetBotVitals(b)
        if cardHpBar and cardMpBar and cardVitalsText then
            if cardHpBar.SetValue then cardHpBar:SetValue(hpPct or 100) end
            cardHpBar:Show()
            if usesMana and mpPct ~= nil then
                if cardMpBar.SetValue then cardMpBar:SetValue(mpPct) end
                cardMpBar:Show()
                cardVitalsText:SetText(string.format("|cff55ff55HP %d%%|r  |cff5599ffMP %d%%|r", hpPct or 100, mpPct))
            elseif hpPct ~= nil then
                if cardMpBar.SetValue then cardMpBar:SetValue(0) end
                cardMpBar:Hide()
                cardVitalsText:SetText(string.format("|cff55ff55HP %d%%|r", hpPct))
            else
                cardMpBar:Hide()
                cardVitalsText:SetText("|cff909090HP --|r")
            end
            cardVitalsText:Show()
        end
        local hex = STATE_COLORS[b.state] or "c0c0c0"
        local r, g, bColor = HexColor(hex)
        FlatBackdrop(statePill, { r * 0.22, g * 0.22, bColor * 0.22 }, 0.60, { r * 0.7, g * 0.7, bColor * 0.7 }, 0.85)
        statePillText:SetText("|cff" .. hex .. string.upper(b.state) .. "|r")
        statePill:SetWidth(statePillText:GetStringWidth() + 18)
        statePill:Show()
        tierText:SetText("tier |cff" .. (TIER_COLORS[b.tier] or "c0c0c0") .. b.tier .. "|r")
    else
        statePill:Hide()
        tierText:SetText("")
        if cardRoleText then cardRoleText:SetText("") end
        if cardHpBar then cardHpBar:Hide() end
        if cardMpBar then cardMpBar:Hide() end
        if cardVitalsText then cardVitalsText:Hide() end
        cardIcon:SetTexture("Interface\\Icons\\INV_Misc_Spyglass_03")
        cardIcon:SetTexCoord(0.08, 0.92, 0.08, 0.92)
        cardName:SetText(BotCache.name ~= "" and ("|cffa0a0a0" .. BotCache.name .. "|r") or "No bot selected")
        cardSub:SetText("|cff909090Pick one on the left, or target a bot and press Start Autopilot.|r")
        cardDoing:SetText("")
    end
end

UpdateFooterCamera = function()
    if not cameraDot or not cameraText or not followButton then return end
    if M.watching then
        local b = BotByGuid(M.watching)
        followButton:SetText("Stop camera")
        cameraDot:SetVertexColor(0.3, 1, 0.3)
        cameraText:SetText("Camera on |cffffffff" .. ((b and b.name) or M.watchName or "?") .. "|r" ..
            ((M.watchNote and M.watchNote ~= "") and ("  |cff909090" .. M.watchNote .. "|r") or ""))
    else
        followButton:SetText("Follow camera")
        cameraDot:SetVertexColor(0.4, 0.4, 0.4)
        cameraText:SetText("|cff909090Camera: your own" ..
            ((M.watchNote and M.watchNote ~= "") and ("  " .. M.watchNote) or "") .. "|r")
    end
    cameraText:SetWidth(math.max(1, math.min(150, cameraText:GetStringWidth() + 2)))
    SetEnabled(followButton, SelectedBot() ~= nil or M.watching ~= nil)
end

UpdateServerState = function()
    if not serverPill or not serverPillText then return end
    if M.allowed then
        local r, g, bColor = HexColor("60e060")
        FlatBackdrop(serverPill, { r * 0.25, g * 0.25, bColor * 0.25 }, 0.60, { r * 0.7, g * 0.7, bColor * 0.7 }, 0.85)
        serverPillText:SetText("|cff60e060MONITOR ONLINE|r")
        serverPill:SetWidth(serverPillText:GetStringWidth() + 18)
    elseif M.denied then
        local r, g, bColor = HexColor("ff6060")
        FlatBackdrop(serverPill, { r * 0.25, g * 0.25, bColor * 0.25 }, 0.60, { r * 0.7, g * 0.7, bColor * 0.7 }, 0.85)
        serverPillText:SetText("|cffff6060NO ACCESS|r")
        serverPill:SetWidth(serverPillText:GetStringWidth() + 18)
    else
        local r, g, bColor = HexColor("a0a0a0")
        FlatBackdrop(serverPill, { r * 0.25, g * 0.25, bColor * 0.25 }, 0.60, { r * 0.7, g * 0.7, bColor * 0.7 }, 0.85)
        serverPillText:SetText("|cffa0a0a0CONNECTING|r")
        serverPill:SetWidth(serverPillText:GetStringWidth() + 18)
    end
end

local function ClearSelectedBot()
    local prevErr = BotCache and BotCache.lastActionError or nil
    local prevErrTime = BotCache and BotCache.lastActionErrorTime or nil
    local prevErrHist = BotCache and BotCache.errorHistory or nil
    local prevErrCount = BotCache and BotCache.errorCount or 0
    local prevCmdNotice = BotCache and BotCache.lastCommandNotice or nil
    local prevCmdTime = BotCache and BotCache.lastCommandNoticeTime or nil
    local prevCmdHist = BotCache and BotCache.commandHistory or nil
    if BotCache and BotCache.name ~= "" then
        CompanionCaches[BotCache.name] = BotCache
    end
    M.selected = nil
    M.selectedName = nil
    M.pageData, M.pageLines, M.pageText = {}, {}, ""
    M.pending, M.waiting = nil, false
    BotCache = AF_CopyTable(DefaultBotCache)
    BotCache.lastActionError = prevErr
    BotCache.lastActionErrorTime = prevErrTime
    BotCache.errorHistory = prevErrHist
    BotCache.errorCount = prevErrCount
    BotCache.lastCommandNotice = prevCmdNotice
    BotCache.lastCommandNoticeTime = prevCmdTime
    BotCache.commandHistory = prevCmdHist
    if AFSelectGoalBot then AFSelectGoalBot(nil) end
    if AFSelectInspectorBot then AFSelectInspectorBot(nil, nil) end
    if AFSelectClassGridBot then AFSelectClassGridBot(nil, nil) end
end

SelectBot = function(guid, allowChat)
    local previous = M.selected
    M.selected = tostring(guid)
    M.gone = false
    local picked = BotByGuid(guid)
    if picked then
        GetSettings().selectedCompanion = picked.name
        if M.requestedBotName == picked.name then
            M.requestedBotName = nil
        end
        if previous ~= M.selected then
            if BotCache.name ~= "" then CompanionCaches[BotCache.name] = BotCache end
            BotCache = CompanionCaches[picked.name] or AF_CopyTable(DefaultBotCache)
            M.pageData, M.pageLines, M.pageText = {}, {}, ""
            M.pending, M.waiting = nil, false
            if AFSelectGoalBot then AFSelectGoalBot(picked.name) end
            if AFSelectInspectorBot then AFSelectInspectorBot(picked.guid, picked.name) end
            if AFSelectClassGridBot then AFSelectClassGridBot(picked.guid, picked.name) end
        end
        M.selectedName = picked.name
        BotCache.guid = tonumber(guid) and tostring(guid) or nil
        BotCache.name = picked.name
        BotCache.class = CLASS_FILES[picked.class] or "Warrior"
        BotCache.level = picked.level
        BotCache.zone = picked.zone
    end
    if picked and tonumber(M.selected) and AF_HasAddonChannel() then
        -- Overview requests broadcast companion telemetry for every tab.
        local pageKey = M.pages[GetSettings().activeTab]
        AF_SendMonitorAddon("PAGE\t" .. M.selected .. "\toverview", true)
        if pageKey then
            M.waiting, M.askedAt = true, GetTime()
            if pageKey ~= "overview" then
                AF_SendMonitorAddon("PAGE\t" .. M.selected .. "\t" .. pageKey, true)
            end
        end
    elseif picked and picked.name and allowChat then
        SendChatMessage(".af inspect " .. picked.name)
    end
    if UpdateBotCard then UpdateBotCard() end
    if UpdateFooterCamera then UpdateFooterCamera() end
    if RefreshRosterList then RefreshRosterList() end
    if RefreshMasterTab then RefreshMasterTab() end
end

OnMonitorMessage = function(msg)
    local f = SplitTabs(msg)
    local kind = f[1]

    if kind == "H" then
        M.allowed = (f[2] ~= "0")
        if M.allowed then M.denied = nil end
        M.active = (f[3] == "active")
        M.offReasons = {}
        if M.allowed then
            AF_SendMonitorAddon("LIST")
        end
        if UpdateServerState then UpdateServerState() end
    elseif kind == "LB" then
        M.incoming = {}
    elseif kind == "L" and M.incoming then
        table.insert(M.incoming, {
            guid = f[2],
            name = f[3] or "?",
            level = tonumber(f[4]) or 0,
            class = tonumber(f[5]) or 1,
            zone = f[6] or "",
            tier = f[7] or "foreground",
            state = f[8] or "idle",
            doing = f[9] or "",
        })
    elseif kind == "LZ" and M.incoming then
        table.sort(M.incoming, function(a, b) return (a.name or "") < (b.name or "") end)
        M.bots = M.incoming
        M.incoming = nil
        M.rosterKnown = true
        if M.requestedBotName and GetTime() > (M.requestedBotUntil or 0) then
            M.requestedBotName = nil
        end
        local selectedInList = nil
        if M.selected then
            for _, bot in ipairs(M.bots) do
                if tostring(bot.guid) == tostring(M.selected) then
                    selectedInList = bot
                    break
                end
            end
        end
        local preferredName = M.requestedBotName
        if not preferredName and not selectedInList then
            preferredName = GetSettings().selectedCompanion
        end
        if preferredName then
            local preferredLower = string.lower(preferredName)
            for _, bot in ipairs(M.bots) do
                if string.lower(bot.name or "") == preferredLower then
                    SelectBot(bot.guid)
                    selectedInList = bot
                    break
                end
            end
        end
        if table.getn(M.bots) == 0 then
            ClearSelectedBot()
        elseif not selectedInList then
            local found = nil
            for _, b in ipairs(M.bots) do
                if b.name == BotCache.name then found = b; break end
            end
            if found then
                SelectBot(found.guid)
            else
                SelectBot(M.bots[1].guid)
            end
        end
        if RefreshRosterList then RefreshRosterList() end
        if UpdateBotCard then UpdateBotCard() end
        if UpdateFooterCamera then UpdateFooterCamera() end
    elseif kind == "B" then
        M.pending = { guid = f[2], page = f[3], lines = {}, partial = "" }
    elseif kind == "P" and M.pending then
        local piece = f[3] or ""
        if f[2] == "c" then
            M.pending.partial = M.pending.partial .. piece
        else
            local full = M.pending.partial .. piece
            M.pending.partial = ""
            if string.find(full, "\n", 1, true) then
                local pos = 1
                local flen = string.len(full)
                while pos <= flen do
                    local nl = string.find(full, "\n", pos, true)
                    if nl then
                        table.insert(M.pending.lines, string.sub(full, pos, nl - 1))
                        pos = nl + 1
                    else
                        table.insert(M.pending.lines, string.sub(full, pos))
                        break
                    end
                end
                if string.sub(full, -1) == "\n" then
                    table.insert(M.pending.lines, "")
                end
            else
                table.insert(M.pending.lines, full)
            end
        end
    elseif kind == "Z" and M.pending then
        local p = M.pending
        M.pending = nil
        if f[2] ~= p.guid or f[3] ~= p.page then return end
        M.waiting = false
        M.pageAt = GetTime()
        if p.guid == M.selected then
            M.pageLines = p.lines
            M.pageLinesByPage = M.pageLinesByPage or {}
            M.pageLinesByPage[p.page] = p.lines
            M.pageData = M.pageData or {}
            M.pageData[p.page] = FormatServerPageText(p.lines)
            M.pageText = M.pageData[p.page]
            if updatedText then
                updatedText:SetText("updated " .. date("%H:%M:%S"))
            end
            if RefreshMasterTab then RefreshMasterTab() end
        end
    elseif kind == "W" then
        local state = f[2]
        M.watchNote = f[5] or ""
        if state == "off" then
            M.watching = nil
        else
            M.watching = f[3]
            M.watchName = f[4]
        end
        if UpdateFooterCamera then UpdateFooterCamera() end
    elseif kind == "G" then
        M.waiting = false
        M.listAt = 0
        if f[2] == M.selected then
            table.insert(M.pageLines, 1, "# OFFLINE - last known state below; this page resumes if it logs back in")
            M.pageText = FormatServerPageText(M.pageLines)
            if updatedText then
                updatedText:SetText("offline since " .. date("%H:%M:%S"))
            end
            if RefreshMasterTab then RefreshMasterTab() end
        end
    elseif kind == "M" then
        M.waiting = false
        local text = f[2] or ""
        local why = AF_Match(text, "^Autopilot is off: (.*)$")
        if why then
            table.insert(M.offReasons, why)
            if UpdateServerState then UpdateServerState() end
            return
        end
        if string.find(text, "AzerothFriend.Monitor.", 1, true) or string.find(text, "OllamaChat.Monitor.", 1, true) or string.find(text, "Monitor disabled", 1, true) or string.find(text, "insufficient privileges", 1, true) then
            M.allowed = false
            M.denied = text
            M.requestedBotName = nil
            M.requestedBotUntil = 0
            if UpdateServerState then UpdateServerState() end
            if RefreshRosterList then RefreshRosterList() end
        elseif text ~= "" then
            M.lastError = text
            M.requestedBotName = nil
            M.requestedBotUntil = 0
            if BotCache then
                BotCache.lastActionError = text
                BotCache.lastActionErrorTime = date("%H:%M:%S")
            end
            print(COLORS.ALERT .. "AzerothFriend: " .. COLORS.RESET .. text)
            if UpdateBotCard then UpdateBotCard() end
            if RefreshMasterTab then RefreshMasterTab() end
        end
    end
end

-- Safe FontString or Frame text setter with dynamic scrolling height calculation
local function SetContainerText(container, text)
    if not container then return end
    text = text or ""
    if M and M.plain then
        text = string.gsub(string.gsub(text, "|c%x%x%x%x%x%x%x%x", ""), "|r", "")
    end
    local parent = container:GetParent()
    local minHeight = (parent and parent.GetHeight and parent:GetHeight()) or 330
    local parentW = (parent and parent.GetWidth and parent:GetWidth()) or (container.GetWidth and container:GetWidth()) or 646
    if container.__afLastText == text and container.__afWidth == parentW and container.__afMinHeight == minHeight then return end
    container.__afLastText = text
    container.__afWidth, container.__afMinHeight = parentW, minHeight

    local name = container.GetName and container:GetName() or ""
    local fs = (name ~= "" and getglobal(name .. "Text")) or (container.GetFontString and container:GetFontString()) or container.text

    if fs and fs.SetText then
        if container.SetWidth then
            container:SetWidth(math.max(parentW - 8, 220))
        end
        if fs.SetWidth then
            fs:SetWidth(math.max(parentW - 20, 200))
        end
        fs:SetText(text)
        local contentHeight = AF_EstimateTextHeight(text, math.max(parentW - 20, 200), minHeight)
        local totalH = math.max(contentHeight + 24, minHeight)
        if container.SetHeight then
            container:SetHeight(totalH)
        end
        if fs.SetHeight then
            fs:SetHeight(totalH)
        end
        if AF_SyncScrollFrame then
            AF_SyncScrollFrame(parent, false)
        elseif parent and parent.UpdateScrollChildRect then
            parent:UpdateScrollChildRect()
        end
        return
    end

    if container.SetText then
        container:SetText(text)
    end
    if container.GetContentHeight then
        local contentHeight = container:GetContentHeight() or 0
        local parent = container:GetParent()
        local minHeight = (parent and parent.GetHeight and parent:GetHeight()) or 330
        if container.SetHeight then
            container:SetHeight(math.max(contentHeight + 24, minHeight))
        end
        if AF_SyncScrollFrame then
            AF_SyncScrollFrame(parent, false)
        elseif parent and parent.UpdateScrollChildRect then
            parent:UpdateScrollChildRect()
        end
    end
end

-- Multiline unflattening (converts "|" delimiters into real lines)
local function UnflattenLines(text)
    if not text then return {} end
    local lines = {}
    for line in string.gfind(text, "([^|]+)") do
        local trimmed = string.gsub(string.gsub(line, "^%s+", ""), "%s+$", "")
        if trimmed ~= "" then
            table.insert(lines, trimmed)
        end
    end
    return lines
end

local function Trim(text)
    return string.gsub(string.gsub(tostring(text or ""), "^%s+", ""), "%s+$", "")
end

local function RequestBotApiCatalog()
    BotCache.catalogSilenceUntil = GetTime() + 6
    local botName = BotCache.name
    if not botName or botName == "" then
        local targetName = UnitName("target")
        if targetName and UnitIsPlayer("target") and not UnitIsUnit("target", "player") then
            botName = targetName
            BotCache.name = targetName
        end
    end
    if botName and botName ~= "" then
        SendChatMessage(".af catalog all " .. botName)
    else
        SendChatMessage(".af catalog all")
    end
end

-- ----------------------------------------------------------------------------
-- Content Formatters
-- ----------------------------------------------------------------------------

-- 0. Format Overview Dashboard (Master Tab 1)
local function FormatOverviewText()
    if BotCache.name == "" and not SelectedBot() then
        return COLORS.HEADER .. "AzerothFriend Companion & Autopilot HUD" .. COLORS.RESET ..
            "\n\n" .. COLORS.VALUE .. "Waiting for companion telemetry. Select an online bot in the roster or press Sync." .. COLORS.RESET ..
            "\n\n" .. COLORS.MUTED .. (M.denied or (M.allowed and "Monitor connected; no companion selected." or "Connecting to the server monitor...")) .. COLORS.RESET
    end
    local out = {}
    local name = (BotCache and BotCache.name and BotCache.name ~= "") and BotCache.name or "Companion"
    local lvl = (BotCache and BotCache.level) or 80
    local cls = (BotCache and BotCache.class) or "Warrior"
    local race = (BotCache and BotCache.race) or ""

    -- Bot Profile & Posture
    table.insert(out, COLORS.LABEL .. "Companion: " .. COLORS.RESET .. COLORS.SUCCESS .. name .. COLORS.RESET ..
                 COLORS.MUTED .. " | Level " .. COLORS.WARNING .. lvl .. " " .. race .. " " .. cls .. COLORS.RESET ..
                 COLORS.MUTED .. " | HP: " .. COLORS.RESET .. COLORS.VALUE .. ((BotCache and BotCache.health) or "100%") .. COLORS.RESET ..
                 COLORS.MUTED .. " | Power: " .. COLORS.RESET .. COLORS.VALUE .. ((BotCache and BotCache.power) or "100%") .. COLORS.RESET ..
                 COLORS.MUTED .. " | " .. COLORS.RESET .. FormatTokenHeadline())

    -- Tactical Posture & Autonomy Switches
    local cfgMode = string.lower(tostring((BotCache and BotCache.actionMode) or ""))
    local effMode = string.lower(tostring((BotCache and BotCache.effectiveMode) or ""))
    local modeReason = tostring((BotCache and BotCache.modeReason) or "")
    local isClaimed = (string.upper(tostring(BotCache and BotCache.claimed)) == "CLAIMED")
    local claimText = isClaimed and (COLORS.ALERT .. "Manual control" .. COLORS.RESET) or (COLORS.SUCCESS .. "Manual control off" .. COLORS.RESET)
    local goal = AFGetGoalState and AFGetGoalState() or nil
    local isAuto = goal and goal.enabled
    if isAuto == nil then isAuto = BotCache.autonomyEnabled end
    local autoText = isClaimed and "Paused for manual control" or (isAuto and "ON" or "OFF")

    table.insert(out, COLORS.LABEL .. "Configured Mode: " .. COLORS.RESET .. FormatModeLabel(cfgMode, true) ..
                 COLORS.MUTED .. " | Effective Mode: " .. COLORS.RESET .. FormatModeLabel(effMode, true) ..
                 COLORS.MUTED .. " | Autonomy: " .. COLORS.RESET .. autoText ..
                 COLORS.MUTED .. " | Control: " .. COLORS.RESET .. claimText ..
                 COLORS.MUTED .. " | Mindset: " .. COLORS.RESET .. COLORS.VALUE .. ((BotCache and BotCache.mindset) or "IDLE") .. COLORS.RESET)
    if modeReason ~= "" then
        table.insert(out, COLORS.LABEL .. "Mode Reason: " .. COLORS.RESET .. COLORS.VALUE .. modeReason .. COLORS.RESET)
    end
    if BotCache.life or BotCache.comboPoints or (BotCache.casting and BotCache.casting ~= "idle") then
        local combatDetails = { BotCache.life or "" }
        if BotCache.casting and BotCache.casting ~= "idle" then
            table.insert(combatDetails, BotCache.casting)
        end
        if BotCache.comboPoints and BotCache.comboPoints > 0 then
            table.insert(combatDetails, "Combo points " .. BotCache.comboPoints)
        end
        table.insert(out, table.concat(combatDetails, " | "))
    end

    table.insert(out, "Autopilot handles routine behavior. Autonomy lets the planner choose actions toward a goal.")

    -- Active Action Execution (Thought -> Queued Action -> Result)
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Physical Execution Pipeline:" .. COLORS.RESET)
    if BotCache.orderFeedback then
        local order = BotCache.orderFeedback
        local color = (order.stage == "accepted" or order.stage == "arrived") and COLORS.SUCCESS or COLORS.ALERT
        table.insert(out, COLORS.LABEL .. "Latest order: " .. COLORS.RESET .. order.action .. " | " ..
            color .. order.stage .. COLORS.RESET .. (order.detail ~= "" and (" - " .. order.detail) or ""))
    end
    local actName = (BotCache and BotCache.activeAction) or "None"
    local actSt = (BotCache and BotCache.actionStatus) or "IDLE"
    local actSp = (BotCache and BotCache.actionStep) or "0 of 1"
    local outcomeSuffix = ""
    if BotCache and BotCache.outcomeCode and BotCache.outcomeCode ~= "" then
        local oc = tostring(BotCache.outcomeCode)
        local ocCol = (oc == "ok" or oc == "started") and COLORS.SUCCESS or
                      ((string.find(oc, "interrupt")) and COLORS.ORANGE or COLORS.ALERT)
        outcomeSuffix = COLORS.MUTED .. " | Outcome: " .. COLORS.RESET .. ocCol .. oc .. COLORS.RESET
    end
    table.insert(out, COLORS.LABEL .. "Active Action: " .. COLORS.RESET .. COLORS.SUCCESS .. string.upper(actName) .. COLORS.RESET ..
                 COLORS.MUTED .. " | Status: " .. COLORS.RESET .. COLORS.VALUE .. actSt .. COLORS.RESET ..
                 COLORS.MUTED .. " | Step: " .. COLORS.RESET .. COLORS.ORANGE .. actSp .. COLORS.RESET .. outcomeSuffix)
    if BotCache and BotCache.actionResult and BotCache.actionResult ~= "" then
        table.insert(out, COLORS.LABEL .. "Action Result: " .. COLORS.RESET .. COLORS.SUCCESS .. tostring(BotCache.actionResult) .. COLORS.RESET)
    end
    if BotCache and BotCache.actionError and BotCache.actionError ~= "" then
        table.insert(out, COLORS.LABEL .. "Action Error: " .. COLORS.RESET .. COLORS.ALERT .. tostring(BotCache.actionError) .. COLORS.RESET)
    end
    if BotCache and BotCache.planEvents and table.getn(BotCache.planEvents) > 0 then
        local latest = BotCache.planEvents[table.getn(BotCache.planEvents)]
        if type(latest) == "table" and latest.kind and latest.kind ~= "" then
            local kCol = COLORS.VALUE
            if latest.kind == "plan_step_started" then kCol = COLORS.CYAN
            elseif latest.kind == "plan_step_completed" then kCol = COLORS.SUCCESS
            elseif latest.kind == "plan_step_failed" then kCol = COLORS.ALERT
            elseif latest.kind == "plan_interrupted" then kCol = COLORS.ORANGE
            end
            local evLine = COLORS.LABEL .. "Latest Plan Step: " .. COLORS.RESET .. kCol .. latest.kind .. COLORS.RESET
            if latest.action_type and latest.action_type ~= "" then
                evLine = evLine .. COLORS.MUTED .. " [" .. tostring(latest.action_type) .. "]" .. COLORS.RESET
            end
            if latest.outcome_code and latest.outcome_code ~= "" then
                evLine = evLine .. COLORS.MUTED .. " (" .. tostring(latest.outcome_code) .. ")" .. COLORS.RESET
            end
            if latest.detail and latest.detail ~= "" then
                evLine = evLine .. COLORS.MUTED .. " - " .. tostring(latest.detail) .. COLORS.RESET
            end
            table.insert(out, evLine)
        end
    end
    if BotCache and BotCache.movementTarget and BotCache.movementTarget ~= "None" and BotCache.movementTarget ~= "" then
        table.insert(out, COLORS.LABEL .. "Movement Target: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.movementTarget .. COLORS.RESET)
    end
    if BotCache and BotCache.lastActionError and BotCache.lastActionError ~= "" then
        table.insert(out, COLORS.ALERT .. "[SUPPRESSED ERROR]: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.lastActionError .. COLORS.RESET ..
                     COLORS.MUTED .. " (chat spam blocked)" .. COLORS.RESET)
    end
    if BotCache and BotCache.lastCommandNotice and BotCache.lastCommandNotice ~= "" then
        table.insert(out, COLORS.CYAN .. "[COMMAND]: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.lastCommandNotice .. COLORS.RESET ..
                     COLORS.MUTED .. " (" .. (BotCache.lastCommandNoticeTime or "recent") .. ")" .. COLORS.RESET)
    end

    -- LiveState & Preflight Health (only from server-published fields)
    local hasTransport = BotCache and BotCache.transport and BotCache.transport ~= "UNKNOWN"
    local hasPreflight = BotCache and BotCache.preflightStatus and BotCache.preflightStatus ~= ""
    if hasTransport or hasPreflight then
        local hParts = {}
        if hasTransport then
            local tr = tostring(BotCache.transport)
            local trCol = (tr == "LIVE" and COLORS.SUCCESS) or
                          (tr == "STALLED" and COLORS.ALERT) or
                          (tr == "HANDSHAKE" and COLORS.WARNING) or COLORS.MUTED
            local trStr = COLORS.LABEL .. "LiveState: " .. COLORS.RESET .. trCol .. tr .. COLORS.RESET
            if BotCache.diagNote and BotCache.diagNote ~= "" then
                trStr = trStr .. COLORS.MUTED .. " (" .. tostring(BotCache.diagNote) .. ")" .. COLORS.RESET
            end
            table.insert(hParts, trStr)
        end
        if hasPreflight then
            local pf = string.upper(tostring(BotCache.preflightStatus))
            local pfCol = (pf == "OK" and COLORS.SUCCESS) or (pf == "WARN" and COLORS.WARNING) or COLORS.ALERT
            local pfStr = COLORS.LABEL .. "Preflight: " .. COLORS.RESET .. pfCol .. pf .. COLORS.RESET
            if BotCache.preflightWarnings ~= nil or BotCache.preflightFailures ~= nil then
                pfStr = pfStr .. COLORS.MUTED .. " (W:" .. tostring(BotCache.preflightWarnings or 0) ..
                        " F:" .. tostring(BotCache.preflightFailures or 0) .. ")" .. COLORS.RESET
            end
            table.insert(hParts, pfStr)
        end
        table.insert(out, "\n" .. table.concat(hParts, COLORS.MUTED .. " | " .. COLORS.RESET))
    end

    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Real-time Thinking" .. COLORS.RESET)
    local curThought = (BotCache and BotCache.thought and BotCache.thought ~= "" and BotCache.thought ~= "None") and BotCache.thought or "Awaiting companion guidance..."
    table.insert(out, COLORS.CYAN .. '"' .. curThought .. '"' .. COLORS.RESET)
    local cadenceLabel = NormalizeThinkingBracket(BotCache and BotCache.thinkingCadence)
    local engineStr = (BotCache and BotCache.model and BotCache.model ~= "") and BotCache.model or "Default"
    table.insert(out, COLORS.LABEL .. "Cadence: " .. COLORS.RESET .. COLORS.VALUE .. string.upper(cadenceLabel) .. COLORS.RESET ..
                 COLORS.MUTED .. " | Model: " .. COLORS.RESET .. COLORS.CYAN .. engineStr .. COLORS.RESET)
    if BotCache.deepReasoning ~= "" and BotCache.deepReasoning ~= "None" then
        table.insert(out, COLORS.LABEL .. "Deep Reasoning: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.deepReasoning .. COLORS.RESET)
    end

    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Next Prompts & Planned Actions" .. COLORS.RESET)
    local nextCmd = (BotCache and BotCache.nextAction and BotCache.nextAction ~= "" and BotCache.nextAction ~= "None") and BotCache.nextAction or ""
    local sugAct = (BotCache.suggestedActions ~= "" and BotCache.suggestedActions)
        or (goal and goal.suggested_actions and goal.suggested_actions ~= "" and goal.suggested_actions)
        or ""
    local actSum = (goal and goal.action_summary and goal.action_summary ~= "" and goal.action_summary)
        or (BotCache and BotCache.actionSummary and BotCache.actionSummary ~= "" and BotCache.actionSummary)
        or ""
    table.insert(out, COLORS.LABEL .. "Next Action: " .. COLORS.RESET .. COLORS.SUCCESS .. (nextCmd ~= "" and nextCmd or "Idle / Awaiting planner") .. COLORS.RESET)
    if BotCache.lastQueuedActions ~= "" then
        table.insert(out, COLORS.LABEL .. "Queued Action(s): " .. COLORS.RESET .. COLORS.CYAN .. BotCache.lastQueuedActions .. COLORS.RESET)
    end
    if BotCache.nextPrompt ~= "" then
        table.insert(out, COLORS.LABEL .. "Next Prompt: " .. COLORS.RESET .. COLORS.CYAN .. BotCache.nextPrompt .. COLORS.RESET)
    end
    if sugAct ~= "" then
        table.insert(out, COLORS.LABEL .. "Suggested Next: " .. COLORS.RESET .. COLORS.CYAN .. sugAct .. COLORS.RESET ..
                     (actSum ~= "" and (COLORS.MUTED .. " (" .. actSum .. ")" .. COLORS.RESET) or ""))
    end
    table.insert(out, COLORS.LABEL .. "Trigger Event: " .. COLORS.RESET .. COLORS.VALUE .. (BotCache.triggerEvent or "None") .. COLORS.RESET ..
                 COLORS.MUTED .. " | Plan ID: " .. COLORS.RESET .. COLORS.VALUE .. (BotCache.planId or "None") .. COLORS.RESET)

    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Real-time Token Breakdown" .. COLORS.RESET)
    local tokens = BotCache.lastTokens or {}
    table.insert(out, COLORS.LABEL .. "P / C / R / Total: " .. COLORS.RESET .. COLORS.VALUE ..
                 string.format("%s / %s / %s / %s", tokens.prompt or "--", tokens.completion or "--", tokens.reasoning or "--", tokens.total or "--") .. COLORS.RESET ..
                 COLORS.MUTED .. " | Session: " .. COLORS.RESET .. COLORS.GOLD .. tostring(BotCache.sessionTokens) .. " tok" .. COLORS.RESET ..
                 COLORS.MUTED .. " (" .. tostring(BotCache.sessionCalls) .. " calls)" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Token Velocity: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.activityLevel .. COLORS.RESET ..
                 COLORS.MUTED .. " (" .. BotCache.activityReason .. ")" .. COLORS.RESET)

    table.insert(out, "")
    local memSum = (goal and goal.memory_summary and goal.memory_summary ~= "" and goal.memory_summary)
        or (BotCache and BotCache.memory and BotCache.memory ~= "" and BotCache.memory ~= "None" and BotCache.memory)
        or ""
    if memSum ~= "" then
        table.insert(out, COLORS.LABEL .. "Recent Memory: " .. COLORS.RESET .. COLORS.VALUE .. memSum .. COLORS.RESET)
    end
    if BotCache and BotCache.memories and table.getn(BotCache.memories) > 0 then
        local mTotal = table.getn(BotCache.memories)
        local mStart = math.max(1, mTotal - 2)
        for i = mTotal, mStart, -1 do
            local m = BotCache.memories[i]
            if type(m) == "table" and m.text and m.text ~= "" then
                table.insert(out, COLORS.MUTED .. "  [" .. tostring(m.time or "--:--") .. "] " .. COLORS.RESET .. COLORS.VALUE .. tostring(m.text) .. COLORS.RESET)
            end
        end
    end
    if BotCache and BotCache.thoughtHistory and table.getn(BotCache.thoughtHistory) > 1 then
        local tTotal = table.getn(BotCache.thoughtHistory)
        local tStart = math.max(1, tTotal - 2)
        for i = tTotal - 1, tStart, -1 do
            local th = BotCache.thoughtHistory[i]
            if type(th) == "table" and th.text and th.text ~= "" then
                table.insert(out, COLORS.MUTED .. "  Prev Thought [" .. tostring(th.time or "--:--") .. "]: " .. tostring(th.text) .. COLORS.RESET)
            end
        end
    end

    -- Master Link & Location
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Party Master & Surroundings:" .. COLORS.RESET)
    if BotCache and BotCache.masterName and BotCache.masterName ~= "None" and BotCache.masterName ~= "" then
        local distColor = (BotCache.masterDist or 0) < 10 and COLORS.SUCCESS or ((BotCache.masterDist or 0) < 30 and COLORS.WARNING or COLORS.ALERT)
        table.insert(out, COLORS.LABEL .. "Master: " .. COLORS.RESET .. COLORS.PURPLE .. BotCache.masterName .. COLORS.RESET ..
                     COLORS.LABEL .. " | Distance: " .. COLORS.RESET .. distColor .. (BotCache.masterDist or 0) .. "y" .. COLORS.RESET ..
                     COLORS.LABEL .. " | Master Target: " .. COLORS.RESET .. COLORS.VALUE .. (BotCache.masterTarget or "None") .. COLORS.RESET)
    else
        table.insert(out, COLORS.MUTED .. "  No party master linked. Operating independently." .. COLORS.RESET)
    end
    local zoneText = (BotCache and BotCache.zone) or (SelectedBot() and SelectedBot().zone) or ""
    if zoneText ~= "" then
        table.insert(out, COLORS.LABEL .. "Location: " .. COLORS.RESET .. COLORS.VALUE .. zoneText .. COLORS.RESET)
    end
    local numSurr = (BotCache and BotCache.surroundings and table.getn(BotCache.surroundings)) or 0
    table.insert(out, COLORS.LABEL .. "Nearby Entities: " .. COLORS.RESET .. COLORS.VALUE .. numSurr .. " detected" .. COLORS.RESET ..
                 (BotCache and BotCache.crowdCount and BotCache.crowdCount > numSurr and (COLORS.WARNING .. " (Crowd filter: " .. BotCache.crowdCount .. " total)" .. COLORS.RESET) or ""))

    -- If server overview lines were received, append watchdog stats!
    if M.pageData and M.pageData["overview"] then
        table.insert(out, "\n" .. COLORS.SUBHEADER .. "Server Monitor Telemetry:" .. COLORS.RESET)
        table.insert(out, M.pageData["overview"])
    end

    return table.concat(out, "\n")
end

-- 1. Format Context & Surroundings (Zero Extra Tokens)
local function FormatContextText()
    local out = {}
    table.insert(out, COLORS.HEADER .. "Bot Character Self-Context & Surroundings Radar" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "Extracted natively from C++ memory (0 LLM Tokens)" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. string.rep("-", 46) .. COLORS.RESET)

    -- Bot Profile
    table.insert(out, COLORS.LABEL .. "Companion: " .. COLORS.RESET .. COLORS.SUCCESS .. BotCache.name .. COLORS.RESET ..
                 COLORS.MUTED .. " | Level " .. COLORS.WARNING .. BotCache.level .. " " .. BotCache.race .. " " .. BotCache.class .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Health: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.health .. COLORS.RESET ..
                 COLORS.MUTED .. " | Power: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.power .. COLORS.RESET)

    -- Companion Master Tracking (Primary Focus)
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Companion Master Status (Primary Focus):" .. COLORS.RESET)
    if BotCache.masterName and BotCache.masterName ~= "None" then
        local distColor = BotCache.masterDist < 10 and COLORS.SUCCESS or (BotCache.masterDist < 30 and COLORS.WARNING or COLORS.ALERT)
        table.insert(out, COLORS.LABEL .. "Master: " .. COLORS.RESET .. COLORS.PURPLE .. BotCache.masterName .. COLORS.RESET ..
                     COLORS.LABEL .. " | Distance: " .. COLORS.RESET .. distColor .. BotCache.masterDist .. "y" .. COLORS.RESET)
        local castTag = (BotCache.masterCasting == "Casting") and (COLORS.ALERT .. " [CASTING]" .. COLORS.RESET) or ""
        table.insert(out, COLORS.LABEL .. "Master HP: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.masterHP .. "%" .. COLORS.RESET ..
                     COLORS.LABEL .. " | State: " .. COLORS.RESET .. (string.find(BotCache.masterCombat, "Combat") and (COLORS.ALERT .. BotCache.masterCombat .. COLORS.RESET) or (COLORS.SUCCESS .. BotCache.masterCombat .. COLORS.RESET)) .. castTag)
        if BotCache.masterTarget and BotCache.masterTarget ~= "None" then
            local enemyColor = (BotCache.masterTargetEnemy == "Enemy") and COLORS.ALERT or COLORS.SUCCESS
            table.insert(out, COLORS.LABEL .. "Master Target: " .. COLORS.RESET .. enemyColor .. BotCache.masterTarget .. COLORS.RESET ..
                         COLORS.MUTED .. " (" .. BotCache.masterTargetHP .. "% HP, " .. BotCache.masterTargetEnemy .. ")" .. COLORS.RESET)
        else
            table.insert(out, COLORS.LABEL .. "Master Target: " .. COLORS.RESET .. COLORS.MUTED .. "None (No Target)" .. COLORS.RESET)
        end
    else
        table.insert(out, COLORS.MUTED .. "  No party master linked. Operating independently." .. COLORS.RESET)
    end

    -- Surroundings Radar (30y LOS)
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Nearby Entities & Surroundings Radar (30y LOS):" .. COLORS.RESET)
    if BotCache.crowdCount and BotCache.crowdCount > table.getn(BotCache.surroundings) then
        table.insert(out, COLORS.WARNING .. "  [Crowd Filter: Active - Showing " .. table.getn(BotCache.surroundings) .. " of " .. BotCache.crowdCount .. " entities]" .. COLORS.RESET)
    end

    if table.getn(BotCache.surroundings) == 0 then
        if UnitExists("target") then
            local tName = UnitName("target")
            local tLvl = UnitLevel("target")
            local isEnemy = UnitCanAttack("player", "target")
            local tag = isEnemy and "HOSTILE" or "FRIENDLY"
            table.insert(out, "  " .. (isEnemy and COLORS.ALERT or COLORS.SUCCESS) .. "[" .. (isEnemy and "!" or "+") .. "] " .. tag .. ": " .. tName .. " (Level " .. tLvl .. ")" .. COLORS.RESET)
        end
        table.insert(out, COLORS.MUTED .. "  No surroundings radar telemetry received yet. Click [Sync (0 Tok)] below to refresh." .. COLORS.RESET)
    else
        for _, line in ipairs(BotCache.surroundings) do
            if string.find(line, "FOCUS_TARGET") or string.find(line, "focus_target") then
                table.insert(out, COLORS.GOLD .. "  [* FOCUS] " .. line .. COLORS.RESET)
            elseif string.find(line, "PARTY_BOT") then
                table.insert(out, COLORS.CYAN .. "  [B] " .. line .. COLORS.RESET)
            elseif string.find(line, "FRIENDLY_BOT") then
                table.insert(out, COLORS.PURPLE .. "  [B] " .. line .. COLORS.RESET)
            elseif string.find(line, "ENEMY_PLAYER") then
                table.insert(out, COLORS.ALERT .. "  [P] " .. line .. COLORS.RESET)
            elseif string.find(line, "HOSTILE") or string.find(line, "threat") then
                table.insert(out, COLORS.ALERT .. "  [!] " .. line .. COLORS.RESET)
            elseif string.find(line, "NEUTRAL") then
                table.insert(out, COLORS.WARNING .. "  [-] " .. line .. COLORS.RESET)
            elseif string.find(line, "FRIENDLY") or string.find(line, "questgiver") then
                table.insert(out, COLORS.SUCCESS .. "  [+] " .. line .. COLORS.RESET)
            elseif string.find(line, "LOOT") or string.find(line, "dead_lootable") or string.find(line, "chest") then
                table.insert(out, COLORS.ORANGE .. "  [$] " .. line .. COLORS.RESET)
            elseif string.find(line, "PLAYER") then
                table.insert(out, COLORS.PURPLE .. "  [P] " .. line .. COLORS.RESET)
            else
                table.insert(out, COLORS.LABEL .. "  " .. line .. COLORS.RESET)
            end
        end
    end

    -- Equipment & Bags
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Gear & Inventory:" .. COLORS.RESET)
    local ilvlColor = BotCache.ilvl > 200 and COLORS.PURPLE or (BotCache.ilvl > 100 and COLORS.SUBHEADER or COLORS.SUCCESS)
    table.insert(out, COLORS.LABEL .. "Average Item Level: " .. COLORS.RESET .. ilvlColor .. (BotCache.ilvl > 0 and BotCache.ilvl or "N/A") .. COLORS.RESET)
    if BotCache.spellbook or BotCache.casting then
        table.insert(out, COLORS.LABEL .. "Spellbook: " .. COLORS.RESET .. COLORS.VALUE ..
                     (BotCache.spellbook or "unknown") .. COLORS.RESET ..
                     COLORS.MUTED .. " | Casting: " .. COLORS.RESET ..
                     ((BotCache.casting == "idle") and COLORS.MUTED or COLORS.ORANGE) ..
                     (BotCache.casting or "idle") .. COLORS.RESET)
    end
    local bagColor = BotCache.freeBags > 5 and COLORS.SUCCESS or (BotCache.freeBags > 0 and COLORS.WARNING or COLORS.ALERT)
    table.insert(out, COLORS.LABEL .. "Free Bag Space: " .. COLORS.RESET .. bagColor .. BotCache.freeBags .. " slots" .. COLORS.RESET ..
                 COLORS.MUTED .. " (Total: " .. BotCache.totalBags .. " slots)" .. COLORS.RESET)

    -- Consumables
    table.insert(out, COLORS.LABEL .. "Consumables: " .. COLORS.RESET ..
                 COLORS.VALUE .. "Water: " .. COLORS.CYAN .. BotCache.waterCount .. COLORS.RESET .. COLORS.MUTED .. " | " ..
                 COLORS.VALUE .. "Food: " .. COLORS.ORANGE .. BotCache.foodCount .. COLORS.RESET .. COLORS.MUTED .. " | " ..
                 COLORS.VALUE .. "Potions: " .. COLORS.ALERT .. BotCache.potionsCount .. COLORS.RESET)

    -- Learned Combat Spells
    if BotCache.combatSpells and table.getn(BotCache.combatSpells) > 0 then
        table.insert(out, "\n" .. COLORS.SUBHEADER .. "Learned Combat Spells (" .. table.getn(BotCache.combatSpells) .. " known):" .. COLORS.RESET)
        local spellParts = {}
        for _, sp in ipairs(BotCache.combatSpells) do
            local rankText = (sp.rank and sp.rank ~= "") and (" " .. COLORS.MUTED .. sp.rank .. COLORS.RESET) or ""
            table.insert(spellParts, COLORS.LABEL .. "[" .. sp.id .. "] " .. COLORS.VALUE .. sp.name .. rankText)
        end
        table.insert(out, "  " .. table.concat(spellParts, ", "))
    end

    -- Active Quests
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Active Quests in Log:" .. COLORS.RESET)
    if table.getn(BotCache.activeQuests) == 0 then
        table.insert(out, COLORS.MUTED .. "  No active quests currently tracked." .. COLORS.RESET)
    else
        for _, q in ipairs(BotCache.activeQuests) do
            local tag = q.complete and (COLORS.SUCCESS .. "[COMPLETE] " .. COLORS.RESET) or (COLORS.WARNING .. "[IN PROGRESS] " .. COLORS.RESET)
            local titleStr = q.title or ("Quest ID #" .. q.id)
            table.insert(out, "  " .. tag .. COLORS.VALUE .. titleStr .. COLORS.RESET)
        end
    end

    -- World Environment
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Local World Environment:" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Zone / Subzone: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.zone .. " (" .. BotCache.subzone .. ")" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Resting Area (Inn): " .. COLORS.RESET .. (BotCache.inInn == "Yes" and (COLORS.SUCCESS .. "Yes (Tavern Rest)" .. COLORS.RESET) or (COLORS.MUTED .. "No" .. COLORS.RESET)))
    table.insert(out, COLORS.LABEL .. "Environment Flags: " .. COLORS.RESET ..
                 COLORS.VALUE .. "Outdoors: " .. BotCache.outdoors .. COLORS.RESET .. COLORS.MUTED .. " | " ..
                 COLORS.VALUE .. "Swimming: " .. BotCache.swimming .. COLORS.RESET .. COLORS.MUTED .. " | " ..
                 COLORS.VALUE .. "Mounted: " .. BotCache.mounted .. COLORS.RESET)

    return table.concat(out, "\n")
end

-- 2. Format Mindset & Cognitive Debug Dashboard (Zero Extra Tokens)
local function FormatMindsetDebugText()
    local out = {}
    table.insert(out, COLORS.HEADER .. "Cognitive Mindset & Token Telemetry" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "Real-time AI momentum and token savings tracking" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. string.rep("-", 46) .. COLORS.RESET)

    -- Mindset Status
    table.insert(out, COLORS.SUBHEADER .. "Cognitive Mindset (AI ADHD Prevention):" .. COLORS.RESET)
    local curMindset = tostring(BotCache.mindset or "IDLE")
    local mindsetColor = curMindset == "COMBAT" and COLORS.ALERT or
                         (curMindset == "RESTING" and COLORS.CYAN or
                         (curMindset == "LOOTING" and COLORS.ORANGE or
                         (curMindset == "FOLLOWING" and COLORS.SUCCESS or COLORS.VALUE)))
    table.insert(out, COLORS.LABEL .. "Active Mindset: " .. COLORS.RESET .. mindsetColor .. curMindset .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Commitment Window: " .. COLORS.RESET .. COLORS.WARNING .. tostring(BotCache.commitmentWindow or "15s") .. COLORS.RESET ..
                 COLORS.MUTED .. " (locks goal against ambient distractions)" .. COLORS.RESET)

    local curClaimed = tostring(BotCache.claimed or "RELEASED")
    local claimColor = curClaimed == "CLAIMED" and COLORS.SUCCESS or COLORS.MUTED
    table.insert(out, COLORS.LABEL .. "Bot Agency Lock: " .. COLORS.RESET .. claimColor .. curClaimed .. COLORS.RESET ..
                 COLORS.MUTED .. " (" .. (curClaimed == "CLAIMED" and "manual control" or "available for automation") .. ")" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Action Mode: " .. COLORS.RESET .. FormatModeLabel(BotCache.actionMode, true) ..
                 COLORS.MUTED .. " | Effective: " .. COLORS.RESET .. FormatModeLabel(BotCache.effectiveMode, true) ..
                 (((BotCache.modeReason or "") ~= "") and (COLORS.MUTED .. " | Reason: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache.modeReason) .. COLORS.RESET) or ""))

    -- Token Synergy with mod-llm-chatter
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Token Sharing & Synergy Dashboard:" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Estimated Tokens Saved: " .. COLORS.RESET .. COLORS.SUCCESS .. "~" .. tostring(BotCache.tokensSaved or 0) .. " tokens" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Compound Dialogue Calls: " .. COLORS.RESET .. COLORS.CYAN .. tostring(BotCache.coProcessed or 0) .. COLORS.RESET ..
                 COLORS.MUTED .. " (1 request = actions + speech)" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Zero-Token Sensory Actions: " .. COLORS.RESET .. COLORS.ORANGE .. tostring(BotCache.sensoryReused or 0) .. COLORS.RESET ..
                 COLORS.MUTED .. " (chests/nodes/loot reused)" .. COLORS.RESET)

    -- RAM-First Transport (server-owned values: the UI performs no calculations)
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "RAM-First Live State & Context:" .. COLORS.RESET)
    local transport = tostring(BotCache.transport or "UNKNOWN")
    local transportColor = (transport == "LIVE" and COLORS.SUCCESS) or
                           (transport == "STALLED" and COLORS.ALERT) or
                           (transport == "HANDSHAKE" and COLORS.WARNING) or COLORS.MUTED
    table.insert(out, COLORS.LABEL .. "Transport: " .. COLORS.RESET .. transportColor .. transport .. COLORS.RESET ..
                 COLORS.MUTED .. " (session " .. tostring(BotCache.transportSession or "n/a") ..
                 ", frames " .. tostring(BotCache.transportFrames or 0) ..
                 ", refreshes " .. tostring(BotCache.transportRefreshes or 0) .. ")" .. COLORS.RESET)
    local cacheAge = tonumber(BotCache.cacheAge) or 0
    local cacheColor = (cacheAge <= 5) and COLORS.SUCCESS or ((cacheAge <= 15) and COLORS.WARNING or COLORS.ALERT)
    table.insert(out, COLORS.LABEL .. "RAM Cache Age: " .. COLORS.RESET .. cacheColor .. tostring(cacheAge) .. "s" .. COLORS.RESET ..
                 COLORS.MUTED .. " (freshness window: 5s; stale suspends new planning)" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Planning Context: " .. COLORS.RESET .. COLORS.CYAN .. tostring(BotCache.contextTokens or 0) ..
                 COLORS.RESET .. COLORS.MUTED .. " / " .. tostring(BotCache.contextCeiling or 0) .. " estimated input tokens" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "RAM Footprint: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache.ramBytes or 0) .. " bytes" .. COLORS.RESET ..
                 COLORS.MUTED .. " across " .. tostring(BotCache.ramCachedBots or 0) .. " bot cache(s)" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Latest Summary Age: " .. COLORS.RESET .. COLORS.WARNING .. tostring(BotCache.summaryAge or 0) .. "s" .. COLORS.RESET ..
                 COLORS.MUTED .. " (goal-bound, max 2 per prompt)" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Rollout Stage: " .. COLORS.RESET .. COLORS.HEADER .. tostring(BotCache.rolloutStage or 0) .. COLORS.RESET ..
                 COLORS.MUTED .. " (SQL compatibility: " .. tostring(BotCache.sqlCompat or "OFF") .. ")" .. COLORS.RESET)
    if BotCache.diagNote and BotCache.diagNote ~= "" then
        table.insert(out, COLORS.LABEL .. "Context Diagnostic: " .. COLORS.RESET .. COLORS.ALERT .. tostring(BotCache.diagNote) .. COLORS.RESET)
    end
    if BotCache.preflightStatus and BotCache.preflightStatus ~= "" then
        local pf = string.upper(tostring(BotCache.preflightStatus))
        local pfCol = (pf == "OK" and COLORS.SUCCESS) or (pf == "WARN" and COLORS.WARNING) or COLORS.ALERT
        local pfLine = COLORS.LABEL .. "Preflight Health: " .. COLORS.RESET .. pfCol .. pf .. COLORS.RESET
        if BotCache.preflightWarnings ~= nil or BotCache.preflightFailures ~= nil then
            pfLine = pfLine .. COLORS.MUTED .. " (warnings: " .. tostring(BotCache.preflightWarnings or 0) ..
                     ", failures: " .. tostring(BotCache.preflightFailures or 0) .. ")" .. COLORS.RESET
        end
        table.insert(out, pfLine)
        if BotCache.preflightDetail and BotCache.preflightDetail ~= "" then
            table.insert(out, COLORS.MUTED .. "  " .. tostring(BotCache.preflightDetail) .. COLORS.RESET)
        end
    end

    -- Live Playerbot Strategies (Memory Sampled from Engine)
    if (BotCache.combatStrategies and table.getn(BotCache.combatStrategies) > 0) or
       (BotCache.nonCombatStrategies and table.getn(BotCache.nonCombatStrategies) > 0) then
        table.insert(out, "\n" .. COLORS.SUBHEADER .. "Playerbot Active Strategies (Live Engine Cache):" .. COLORS.RESET)
        if BotCache.combatStrategies and table.getn(BotCache.combatStrategies) > 0 then
            table.insert(out, COLORS.LABEL .. "Combat Strategies: " .. COLORS.RESET .. COLORS.ALERT .. table.concat(BotCache.combatStrategies, ", ") .. COLORS.RESET)
        end
        if BotCache.nonCombatStrategies and table.getn(BotCache.nonCombatStrategies) > 0 then
            table.insert(out, COLORS.LABEL .. "Non-Combat Strategies: " .. COLORS.RESET .. COLORS.SUCCESS .. table.concat(BotCache.nonCombatStrategies, ", ") .. COLORS.RESET)
        end
    end

    -- AI Policy & Configuration
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "AI Model & Reasoning Profile:" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Reasoning Engine: " .. COLORS.RESET .. COLORS.VALUE .. "OpenAI Thinking Policy (Legacy & Newer Models)" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Latency Filter: " .. COLORS.RESET .. COLORS.SUCCESS .. "Active (Suppresses routine ambient interruptions)" .. COLORS.RESET)

    -- Action Diagnostics & Suppressed Errors
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Action Diagnostics (Suppressed from Game Chat):" .. COLORS.RESET)
    if BotCache.lastActionError and BotCache.lastActionError ~= "" then
        table.insert(out, COLORS.LABEL .. "Latest Error: " .. COLORS.RESET .. COLORS.ALERT .. tostring(BotCache.lastActionError) .. COLORS.RESET)
        if BotCache.lastActionErrorTime and BotCache.lastActionErrorTime ~= "" then
            table.insert(out, COLORS.LABEL .. "Timestamp: " .. COLORS.RESET .. COLORS.MUTED .. tostring(BotCache.lastActionErrorTime) .. COLORS.RESET ..
                         COLORS.MUTED .. " (Suppressed count: " .. tostring(BotCache.errorCount or 1) .. ")" .. COLORS.RESET)
        end
    else
        table.insert(out, COLORS.MUTED .. "No action errors recorded. Chat filter active." .. COLORS.RESET)
    end
    if BotCache.errorHistory and table.getn(BotCache.errorHistory) > 0 then
        table.insert(out, "\n" .. COLORS.LABEL .. "Recent Error History (Addon-Only):" .. COLORS.RESET)
        for i = table.getn(BotCache.errorHistory), math.max(1, table.getn(BotCache.errorHistory) - 4), -1 do
            local e = BotCache.errorHistory[i]
            if e then
                local bTag = (e.bot and e.bot ~= "") and (" [" .. tostring(e.bot) .. "]") or ""
                table.insert(out, "  " .. COLORS.MUTED .. "[" .. tostring(e.time or "") .. "]" .. COLORS.RESET .. COLORS.ALERT .. bTag .. " " .. tostring(e.error or "") .. COLORS.RESET)
            end
        end
    end

    return table.concat(out, "\n")
end

-- Shared Fast Brain, Ownership & Failure Holds formatter (Lua 5.0 compatible)
local function FormatFastBrainSection()
    local out = {}
    local owner = tostring((BotCache and BotCache.brainOwner) or "None")
    local ownerReason = tostring((BotCache and BotCache.brainOwnerReason) or "")
    local ticks = tonumber(BotCache and BotCache.brainTicks) or 0
    local actions = tonumber(BotCache and BotCache.brainActions) or 0
    local noMove = (BotCache and BotCache.brainNoMove) and true or false
    local lastBand = tostring((BotCache and BotCache.brainLastBand) or "Idle(0)")
    local lastAction = tostring((BotCache and BotCache.brainLastAction) or "none")
    local lastOutcome = tostring((BotCache and BotCache.brainLastOutcome) or "idle")
    local lastReason = tostring((BotCache and BotCache.brainLastReason) or "")
    local holds = tostring((BotCache and BotCache.brainHolds) or "none")

    local ownerLower = string.lower(owner)
    local ownerColor = (ownerLower == "fastbrain" and COLORS.SUCCESS)
        or ((ownerLower == "playerclaim" or ownerLower == "owner") and COLORS.WARNING)
        or (ownerLower == "planner" and COLORS.CYAN)
        or ((ownerLower == "none" or ownerLower == "") and COLORS.MUTED)
        or COLORS.VALUE
    local outcomeLower = string.lower(lastOutcome)
    local outcomeColor = ((string.find(outcomeLower, "fail") or string.find(outcomeLower, "hold") or string.find(outcomeLower, "block")) and COLORS.ALERT)
        or ((outcomeLower == "ok" or string.find(outcomeLower, "acted") or string.find(outcomeLower, "success")) and COLORS.SUCCESS)
        or COLORS.VALUE
    local holdsColor = (holds ~= "" and string.lower(holds) ~= "none") and COLORS.ALERT or COLORS.MUTED

    table.insert(out, COLORS.SUBHEADER .. "Fast Brain, Ownership & Failure Holds:" .. COLORS.RESET)
    local ownerLine = COLORS.LABEL .. "Brain Owner: " .. COLORS.RESET .. ownerColor .. owner .. COLORS.RESET
    if ownerReason ~= "" then
        ownerLine = ownerLine .. COLORS.MUTED .. " (" .. COLORS.VALUE .. ownerReason .. COLORS.MUTED .. ")" .. COLORS.RESET
    end
    ownerLine = ownerLine .. COLORS.MUTED .. " | NoMove: " .. COLORS.RESET ..
        (noMove and (COLORS.ALERT .. "true" .. COLORS.RESET) or (COLORS.SUCCESS .. "false" .. COLORS.RESET))
    table.insert(out, ownerLine)

    table.insert(out, COLORS.LABEL .. "Fast Ticks / Actions: " .. COLORS.RESET .. COLORS.VALUE .. tostring(ticks) ..
                 " ticks" .. COLORS.RESET .. COLORS.MUTED .. " / " .. COLORS.RESET .. COLORS.CYAN ..
                 tostring(actions) .. " actions" .. COLORS.RESET)

    local decisionLine = COLORS.LABEL .. "Last Decision: " .. COLORS.RESET .. COLORS.GOLD .. lastBand .. COLORS.RESET ..
        COLORS.MUTED .. " -> " .. COLORS.RESET .. COLORS.VALUE .. lastAction .. COLORS.RESET ..
        COLORS.MUTED .. " [" .. COLORS.RESET .. outcomeColor .. lastOutcome .. COLORS.RESET .. COLORS.MUTED .. "]" .. COLORS.RESET
    if lastReason ~= "" then
        decisionLine = decisionLine .. COLORS.MUTED .. " - " .. COLORS.VALUE .. lastReason .. COLORS.RESET
    end
    table.insert(out, decisionLine)

    table.insert(out, COLORS.LABEL .. "Failure Holds: " .. COLORS.RESET .. holdsColor .. holds .. COLORS.RESET)
    return table.concat(out, "\n")
end

local function HasStrategyToken(stratList, needle, prefixMatch)
    if type(stratList) ~= "string" or stratList == "" then return false end
    local target = string.lower(tostring(needle or ""))
    if target == "" then return false end
    for tok in string.gfind(string.lower(stratList), "([^,|;]+)") do
        local t = Trim(tok)
        if t == target then
            return true
        end
        if prefixMatch and string.sub(t, 1, string.len(target)) == target then
            return true
        end
    end
    return false
end

local function FormatStrategiesAndConsensusSection()
    local out = {}
    local rawCo = Trim((BotCache and BotCache.stratsCombat) or "")
    local rawNc = Trim((BotCache and BotCache.stratsNonCombat) or "")
    local rawReact = Trim((BotCache and BotCache.stratsReact) or "")
    local co = (string.lower(rawCo) == "none") and "" or rawCo
    local nc = (string.lower(rawNc) == "none") and "" or rawNc
    local react = (string.lower(rawReact) == "none") and "" or rawReact
    local upgrades = tostring((BotCache and BotCache.gearUpgrades) or "")

    local hasStrats = (co ~= "" or nc ~= "" or react ~= "")
    local aoeOn = false
    if co ~= "" then
        if HasStrategyToken(co, "no aoe", false) then
            aoeOn = false
        elseif HasStrategyToken(co, "aoe", false) or hasStrats then
            aoeOn = true
        end
    end
    local lootOn = HasStrategyToken(nc, "loot", false) or HasStrategyToken(nc, "all loot", false) or
                   HasStrategyToken(nc, "gathering loot", false) or HasStrategyToken(co, "loot", false) or
                   HasStrategyToken(react, "loot", false)
    local potionsOn = HasStrategyToken(react, "potions", false) or HasStrategyToken(co, "potions", false) or
                      HasStrategyToken(nc, "potions", false)
    local threatOn = HasStrategyToken(co, "threat", false) or HasStrategyToken(nc, "threat", false) or
                     HasStrategyToken(react, "threat", false)
    local rpgOn = HasStrategyToken(nc, "rpg", true) or HasStrategyToken(co, "rpg", true) or
                  HasStrategyToken(react, "rpg", true)

    local function FormatLamp(label, isOn)
        local col = isOn and COLORS.SUCCESS or COLORS.MUTED
        return col .. "[" .. label .. ":" .. (isOn and "ON" or "OFF") .. "]" .. COLORS.RESET
    end

    table.insert(out, COLORS.SUBHEADER .. "Live Strategies & Consensus:" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "  co: " .. COLORS.RESET .. COLORS.VALUE .. (co ~= "" and co or "none") .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "  nc: " .. COLORS.RESET .. COLORS.VALUE .. (nc ~= "" and nc or "none") .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "  react: " .. COLORS.RESET .. COLORS.VALUE .. (react ~= "" and react or "none") .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "  Consensus Lamps: " .. COLORS.RESET ..
                 FormatLamp("aoe", aoeOn) .. " " ..
                 FormatLamp("loot", lootOn) .. " " ..
                 FormatLamp("potions", potionsOn) .. " " ..
                 FormatLamp("threat", threatOn) .. " " ..
                 FormatLamp("rpg", rpgOn))
    if upgrades ~= "" then
        table.insert(out, COLORS.LABEL .. "  Gear Upgrades: " .. COLORS.RESET .. COLORS.WARNING .. upgrades .. COLORS.RESET)
    else
        table.insert(out, COLORS.LABEL .. "  Gear Upgrades: " .. COLORS.RESET .. COLORS.MUTED .. "none" .. COLORS.RESET)
    end
    return table.concat(out, "\n")
end

-- 3. Format Actions & Execution Pipeline
local function FormatActionsText()
    local out = {}
    table.insert(out, COLORS.HEADER .. "Action Execution Pipeline & Mindset Matrix" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "Real-time action status, multi-stance composition, and non-overlapping arbitration" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. string.rep("-", 46) .. COLORS.RESET)

    -- Live Pipeline Telemetry
    table.insert(out, COLORS.SUBHEADER .. "Live Execution Status:" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Active Action: " .. COLORS.RESET .. COLORS.SUCCESS .. string.upper(BotCache.activeAction) .. COLORS.RESET)
    local stColor = string.find(string.lower(BotCache.actionStatus), "progress") and COLORS.WARNING or
                    (string.find(string.lower(BotCache.actionStatus), "complete") and COLORS.SUCCESS or COLORS.MUTED)
    table.insert(out, COLORS.LABEL .. "Execution Status: " .. COLORS.RESET .. stColor .. BotCache.actionStatus .. COLORS.RESET)
    if BotCache.lastActionError and BotCache.lastActionError ~= "" then
        table.insert(out, COLORS.LABEL .. "Action Diagnostic: " .. COLORS.RESET .. COLORS.ALERT .. "[SUPPRESSED ERROR] " .. BotCache.lastActionError .. COLORS.RESET)
        table.insert(out, COLORS.MUTED .. "  Logged at " .. (BotCache.lastActionErrorTime or "recent") .. " | Blocked from chat (" .. (BotCache.errorCount or 1) .. " times)" .. COLORS.RESET)
    end
    if BotCache.lastCommandNotice and BotCache.lastCommandNotice ~= "" then
        table.insert(out, COLORS.LABEL .. "Latest Command: " .. COLORS.RESET .. COLORS.CYAN .. BotCache.lastCommandNotice .. COLORS.RESET ..
                     COLORS.MUTED .. " (" .. (BotCache.lastCommandNoticeTime or "recent") .. ")" .. COLORS.RESET)
    end

    -- Dynamic Subsumption & Autonomy Tier
    local combatState = (BotCache.combat == "In Combat" or string.find(BotCache.masterCombat, "Combat"))
    local tetherState = (BotCache.masterDist and BotCache.masterDist > 35) and (COLORS.ALERT .. "EXCEEDED (>35y - Leash Active)" .. COLORS.RESET) or (COLORS.SUCCESS .. "OK (<35y)" .. COLORS.RESET)
    local autonomyTier = combatState and (COLORS.ALERT .. "COMBAT SUPREMACY (Native Playerbot Rotation Active)" .. COLORS.RESET) or
                         ((string.find(BotCache.activeAction, "tavern_rest") or string.find(BotCache.activeAction, "campfire_cook")) and (COLORS.CYAN .. "LIVING DOWNTIME ROUTINE" .. COLORS.RESET) or
                         (COLORS.SUCCESS .. "DYNAMIC SUBSUMPTION (Tethered Autonomy)" .. COLORS.RESET))
    table.insert(out, COLORS.LABEL .. "Autonomy Posture: " .. COLORS.RESET .. autonomyTier)
    table.insert(out, COLORS.LABEL .. "Elastic Tether: " .. COLORS.RESET .. tetherState)

    table.insert(out, COLORS.LABEL .. "Plan Step: " .. COLORS.RESET .. COLORS.ORANGE .. BotCache.actionStep .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Movement Target: " .. COLORS.RESET .. COLORS.VALUE .. BotCache.movementTarget .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Next Queued Step: " .. COLORS.RESET .. COLORS.SUBHEADER .. BotCache.nextAction .. COLORS.RESET)

    table.insert(out, "\n" .. FormatFastBrainSection())
    table.insert(out, "\n" .. FormatStrategiesAndConsensusSection())

    -- Multi-Stance Configuration (Mix & Match)
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Multi-Stance Composition (Mix & Match):" .. COLORS.RESET)
    local curM = string.upper(BotCache.mindset or "IDLE")
    local mColor = curM == "COMBAT" and COLORS.ALERT or (curM == "FOLLOWING" and COLORS.SUCCESS or COLORS.WARNING)
    table.insert(out, COLORS.LABEL .. "Primary Mindset: " .. COLORS.RESET .. mColor .. curM .. COLORS.RESET .. COLORS.MUTED .. " (Active Momentum)" .. COLORS.RESET)

    local moveStance = (curM == "FOLLOWING") and (COLORS.SUCCESS .. "FOLLOWING (Keep formation)" .. COLORS.RESET) or
                       ((string.find(string.lower(BotCache.actionStatus), "stay") or string.find(string.lower(BotCache.activeAction), "stay")) and (COLORS.WARNING .. "HOLD (Position locked)" .. COLORS.RESET) or (COLORS.VALUE .. "AUTO (Contextual)" .. COLORS.RESET))
    table.insert(out, COLORS.LABEL .. "  [1] Movement Layer: " .. COLORS.RESET .. moveStance)

    local combatStance = (curM == "COMBAT") and (COLORS.ALERT .. "ENGAGED (Threat rotation active)" .. COLORS.RESET) or (COLORS.MUTED .. "READY (Assists master on pull)" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "  [2] Combat Layer:   " .. COLORS.RESET .. combatStance)

    local utilStance = (curM == "RESTING") and (COLORS.CYAN .. "RESTING (Food & Drink active)" .. COLORS.RESET) or
                       ((curM == "LOOTING") and (COLORS.ORANGE .. "LOOTING (Corpse / Node gather)" .. COLORS.RESET) or (COLORS.MUTED .. "STANDBY (Automatic post-combat)" .. COLORS.RESET))
    table.insert(out, COLORS.LABEL .. "  [3] Utility Layer:  " .. COLORS.RESET .. utilStance)

    table.insert(out, COLORS.LABEL .. "  [4] Social Layer:   " .. COLORS.RESET .. COLORS.PURPLE .. "CHATTER (LLM Dialogue + Rate-limited Emotes)" .. COLORS.RESET)

    -- Complete List of Available Mindsets
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Available Mindset Catalog:" .. COLORS.RESET)
    local function MindsetTag(name, desc)
        local isActive = (curM == name)
        local prefix = isActive and (COLORS.SUCCESS .. " [>] " .. COLORS.RESET) or (COLORS.MUTED .. " [ ] " .. COLORS.RESET)
        local tagCol = isActive and COLORS.WARNING or COLORS.VALUE
        return prefix .. tagCol .. name .. COLORS.RESET .. COLORS.MUTED .. " - " .. desc .. COLORS.RESET
    end
    table.insert(out, MindsetTag("FOLLOWING", "Anchor to master, guard flank, dynamic crowd deadband."))
    table.insert(out, MindsetTag("COMBAT",    "Assist master, auto threat focus (12s stickiness), class rotation."))
    table.insert(out, MindsetTag("RESTING",   "Eat food & drink water when low on health/mana."))
    table.insert(out, MindsetTag("LOOTING",   "Harvest defeatable corpses, chests, and resource nodes."))
    table.insert(out, MindsetTag("EXPLORING", "Patrol local perimeter and scout uncharted surroundings."))
    table.insert(out, MindsetTag("SOCIAL",    "Ambient reactions, synchronised emotes, chatter dialogue."))
    table.insert(out, MindsetTag("IDLE",      "Passive observation, hold ground, agency lock hold."))

    -- Non-Overlapping Conflict Resolution Rules
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Non-Overlapping Arbitration Rules:" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. "Mindsets can be mixed and matched. Priority arbitration ensures zero overlap:" .. COLORS.RESET)
    table.insert(out, COLORS.ALERT .. " 1. Combat Override: " .. COLORS.RESET .. COLORS.VALUE .. "Hostile pulls instantly suspend Resting, Looting & Patrol." .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. " 2. Vital Recovery: " .. COLORS.RESET .. COLORS.VALUE .. "Low HP/Mana (under 40%) out-of-combat pauses Following for Rest." .. COLORS.RESET)
    table.insert(out, COLORS.ORANGE .. " 3. Loot Sequence: " .. COLORS.RESET .. COLORS.VALUE .. "Nearby corpses are cleared before resuming formation travel." .. COLORS.RESET)
    table.insert(out, COLORS.SUCCESS .. " 4. Travel Baseline: " .. COLORS.RESET .. COLORS.VALUE .. "Following stays active as the default companion anchor." .. COLORS.RESET)
    table.insert(out, COLORS.PURPLE .. " 5. Ambient Speech: " .. COLORS.RESET .. COLORS.VALUE .. "Social chatter operates concurrently without interrupting movement." .. COLORS.RESET)

    -- In-Game Quick Action Triggers
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Cognitive Action & Command Triggers:" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af attack" .. COLORS.RESET .. COLORS.MUTED .. "        - Attack player's current target" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af follow" .. COLORS.RESET .. COLORS.MUTED .. "        - Force formation follow" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af stay / hold" .. COLORS.RESET .. COLORS.MUTED .. "   - Hold ground and stay" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af flee" .. COLORS.RESET .. COLORS.MUTED .. "          - Disengage and retreat to master" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af loot [all]" .. COLORS.RESET .. COLORS.MUTED .. "    - Harvest corpses (all/normal/gray)" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af rest" .. COLORS.RESET .. COLORS.MUTED .. "          - Eat food & drink water" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af rpg [id|?]" .. COLORS.RESET .. COLORS.MUTED .. "    - Execute/query quest objectives" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af accept" .. COLORS.RESET .. COLORS.MUTED .. "        - Accept offered quest from NPC" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af reward [1-6]" .. COLORS.RESET .. COLORS.MUTED .. "  - Select quest completion reward" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af co" .. COLORS.RESET .. COLORS.MUTED .. "            - Toggle major offensive cooldowns" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af open" .. COLORS.RESET .. COLORS.MUTED .. "          - Open lockboxes, clams, containers" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af trainer" .. COLORS.RESET .. COLORS.MUTED .. "       - Learn available class spells" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af grind [rad]" .. COLORS.RESET .. COLORS.MUTED .. "   - Grind & roam nearby (10..100y)" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af mode <mode>" .. COLORS.RESET .. COLORS.MUTED .. "   - combat|travel|idle|social|automatic" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af claim / release" .. COLORS.RESET .. COLORS.MUTED .. " - Take or end manual control" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af action [cmd]" .. COLORS.RESET .. COLORS.MUTED .. "   - Dispatch any catalog action directly" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af run <act|@role>" .. COLORS.RESET .. COLORS.MUTED .. " - Typed action or @role order (/af run help)" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af order <@role> <act>" .. COLORS.RESET .. COLORS.MUTED .. " - Role-targeted order (@all/@tank/@heal/@dps)" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af cancel [scope]" .. COLORS.RESET .. COLORS.MUTED .. " - Cancel pending queue/plan/fishing/hunt" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af ready [@role]" .. COLORS.RESET .. COLORS.MUTED .. "  - Check party readiness & blocks" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af gear | /af bags" .. COLORS.RESET .. COLORS.MUTED .. " - Inspect companion gear and bags" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af goal generate [scope]" .. COLORS.RESET .. COLORS.MUTED .. " - Generate contextual goals (both|long|short)" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af goal set [text]" .. COLORS.RESET .. COLORS.MUTED .. " - Set the focused goal (panel: /af goals)" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af autonomy on|off" .. COLORS.RESET .. COLORS.MUTED .. " - Opt in to self-directed operation" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "  /af cast [spell] [target]" .. COLORS.RESET .. COLORS.MUTED .. " - Request a spell in natural language" .. COLORS.RESET)

    return table.concat(out, "\n")
end

-- Playerbot Semantic Bot API v1. The addon renders only server-reported
-- contracts and outcomes; it does not maintain a client-side action schema.
local function FormatBotApiText()
    local out = {}
    local contract = BotCache.apiContract or {}

    table.insert(out, COLORS.SUBHEADER .. "Latest Capability Execution" .. COLORS.RESET)
    local status = tostring(BotCache.actionStatus or "IDLE")
    local statusLower = string.lower(status)
    local statusColor = string.find(statusLower, "fail") and COLORS.ALERT or
                        (string.find(statusLower, "complete") and COLORS.SUCCESS or COLORS.WARNING)
    table.insert(out, COLORS.LABEL .. "Capability: " .. COLORS.RESET .. COLORS.VALUE ..
                 tostring(BotCache.activeAction or "None") .. COLORS.RESET ..
                 COLORS.MUTED .. " | Status: " .. COLORS.RESET .. statusColor .. status .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Verified: " .. COLORS.RESET ..
                 ((BotCache.actionVerified == "true") and COLORS.SUCCESS or
                  ((BotCache.actionVerified == "false") and COLORS.WARNING or COLORS.MUTED)) ..
                 tostring(BotCache.actionVerified or "pending") .. COLORS.RESET ..
                 COLORS.MUTED .. " | Authority: " .. COLORS.RESET .. COLORS.VALUE ..
                 tostring(BotCache.actionAuthority or "unknown") .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Binding: " .. COLORS.RESET .. COLORS.CYAN ..
                 tostring(BotCache.actionBinding or "unknown") .. COLORS.RESET ..
                 COLORS.MUTED .. " -> " .. tostring(BotCache.actionNativeBinding or "none") .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Completion: " .. COLORS.RESET .. COLORS.VALUE ..
                 tostring(BotCache.actionCompletion or "unknown") .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Parameters: " .. COLORS.RESET .. COLORS.MUTED ..
                 tostring(BotCache.actionParams or "{}") .. COLORS.RESET)
    if BotCache.actionResult and BotCache.actionResult ~= "" then
        table.insert(out, COLORS.LABEL .. "Effects: " .. COLORS.RESET .. COLORS.SUCCESS ..
                     tostring(BotCache.actionResult) .. COLORS.RESET)
    end
    if BotCache.actionError and BotCache.actionError ~= "" then
        table.insert(out, COLORS.LABEL .. "Error: " .. COLORS.RESET .. COLORS.ALERT ..
                     tostring(BotCache.actionError) .. COLORS.RESET)
    end

    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Selected Capability Contract" .. COLORS.RESET)
    if contract.name and contract.name ~= "" then
        table.insert(out, COLORS.HEADER .. contract.name .. COLORS.RESET ..
                     COLORS.MUTED .. " | v" .. tostring(contract.apiVersion or BotCache.apiVersion or 1) ..
                     " r" .. tostring(contract.capabilityRevision or BotCache.capabilityRevision or 1) ..
                     " | " .. tostring(contract.category or "uncategorized") .. COLORS.RESET)
        table.insert(out, COLORS.VALUE .. tostring(contract.description or "") .. COLORS.RESET)
        table.insert(out, COLORS.LABEL .. "Authority: " .. COLORS.RESET .. COLORS.WARNING ..
                     tostring(contract.authority or "unknown") .. COLORS.RESET)
        table.insert(out, COLORS.LABEL .. "Native binding: " .. COLORS.RESET .. COLORS.CYAN ..
                     tostring(contract.bindingKind or "unknown") .. COLORS.RESET .. COLORS.MUTED ..
                     " -> " .. tostring(contract.nativeBinding or "none") .. COLORS.RESET)
        table.insert(out, COLORS.LABEL .. "Completion policy: " .. COLORS.RESET .. COLORS.VALUE ..
                     tostring(contract.completion or "unknown") .. COLORS.RESET)
        table.insert(out, COLORS.LABEL .. "Preconditions: " .. COLORS.RESET .. COLORS.VALUE ..
                     tostring(contract.preconditions or "none") .. COLORS.RESET)
        table.insert(out, COLORS.LABEL .. "Parameters: " .. COLORS.RESET .. COLORS.VALUE ..
                     tostring(contract.parameters or "none") .. COLORS.RESET)
        table.insert(out, COLORS.MUTED .. "Parameter schema: " .. tostring(contract.parameterSchema or "not received") .. COLORS.RESET)
        table.insert(out, COLORS.MUTED .. "Result schema: " .. tostring(contract.resultSchema or "not received") .. COLORS.RESET)
    else
        table.insert(out, COLORS.MUTED .. "Enter a capability above and click Describe to load its server-owned contract." .. COLORS.RESET)
    end
    if BotCache.apiError and BotCache.apiError ~= "" then
        table.insert(out, COLORS.ALERT .. BotCache.apiError .. COLORS.RESET)
    end

    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Curated Capability Index" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. "The list is diagnostic. Raw native passthrough stays hidden unless enabled server-side." .. COLORS.RESET)
    local catalog = BotCache.apiCatalog or {}
    if table.getn(catalog) == 0 then
        table.insert(out, COLORS.MUTED .. "No catalogue response yet. Click Refresh Catalog." .. COLORS.RESET)
    else
        local lastCategory = ""
        for _, entry in ipairs(catalog) do
            if entry.category ~= lastCategory then
                lastCategory = entry.category
                table.insert(out, "\n" .. COLORS.CYAN .. "[" .. string.upper(tostring(lastCategory)) .. "]" .. COLORS.RESET)
            end
            local authorityColor = entry.authority == "owner_command" and COLORS.WARNING or COLORS.SUCCESS
            table.insert(out, "  " .. COLORS.VALUE .. tostring(entry.name) .. COLORS.RESET ..
                         COLORS.MUTED .. " - " .. COLORS.RESET .. authorityColor ..
                         tostring(entry.authority) .. COLORS.RESET)
        end
        if BotCache.apiCatalogTruncated then
            table.insert(out, COLORS.WARNING .. "List truncated by the server; use Describe with an exact capability name." .. COLORS.RESET)
        end
    end

    return table.concat(out, "\n")
end

RefreshBotApiPanel = function()
    local statusText = getglobal("AzerothFriendApiStatusText")
    if statusText then
        local executionColor = BotCache.apiExecution == "ENABLED" and COLORS.SUCCESS or COLORS.ALERT
        statusText:SetText(
            COLORS.LABEL .. "Bot API: " .. COLORS.RESET .. executionColor .. tostring(BotCache.apiExecution) .. COLORS.RESET ..
            COLORS.MUTED .. " | v" .. tostring(BotCache.apiVersion or 0) ..
            " r" .. tostring(BotCache.capabilityRevision or 0) .. COLORS.RESET .. "\n" ..
            COLORS.LABEL .. "Capabilities: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache.apiCuratedCount or 0) .. COLORS.RESET ..
            COLORS.MUTED .. " (autonomous " .. tostring(BotCache.apiAutonomousCount or 0) ..
            ", owner " .. tostring(BotCache.apiOwnerCount or 0) .. ") | Owner tier: " ..
            tostring(BotCache.apiOwnerTier or "UNKNOWN") .. " | Raw: " ..
            tostring(BotCache.apiRawPassthrough or "UNKNOWN") .. " | Discovery: " ..
            tostring(BotCache.apiNativeDiscovery or "UNKNOWN") .. COLORS.RESET)
    end
    if AzerothFriendApiContractBodyFrame then
        SetContainerText(AzerothFriendApiContractBodyFrame, FormatBotApiText())
    end
    if AzerothFriendApiRunButton then
        if BotCache.apiExecution == "ENABLED" then
            AzerothFriendApiRunButton:Enable()
        else
            AzerothFriendApiRunButton:Disable()
        end
    end
end

-- 4. Format Surroundings & Radar
local function FormatSurroundingsText()
    local out = {}
    table.insert(out, COLORS.HEADER .. "Nearby Entities & Objects (30y LOS Radar)" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. string.rep("-", 46) .. COLORS.RESET)

    if BotCache.crowdCount and BotCache.crowdCount > table.getn(BotCache.surroundings) then
        table.insert(out, COLORS.WARNING .. "[Crowd Filter: Active - Showing " .. table.getn(BotCache.surroundings) .. " of " .. BotCache.crowdCount .. " entities]" .. COLORS.RESET)
    end

    if table.getn(BotCache.surroundings) == 0 then
        if UnitExists("target") then
            local tName = UnitName("target")
            local tLvl = UnitLevel("target")
            local isEnemy = UnitCanAttack("player", "target")
            local tag = isEnemy and "HOSTILE" or "FRIENDLY"
            table.insert(out, (isEnemy and COLORS.ALERT or COLORS.SUCCESS) .. "[" .. (isEnemy and "!" or "+") .. "] " .. tag .. ": " .. tName .. " (Level " .. tLvl .. ")" .. COLORS.RESET)
        end
        table.insert(out, COLORS.MUTED .. "No surroundings radar telemetry received yet." .. COLORS.RESET)
        table.insert(out, COLORS.CYAN .. "\nTip: Click [Sync (0 Tok)] below to request a fresh surroundings radar scan from the server." .. COLORS.RESET)
    else
        for _, line in ipairs(BotCache.surroundings) do
            if string.find(line, "FOCUS_TARGET") or string.find(line, "focus_target") then
                table.insert(out, COLORS.GOLD .. "[* FOCUS] " .. line .. COLORS.RESET)
            elseif string.find(line, "PARTY_BOT") then
                table.insert(out, COLORS.CYAN .. "[B] " .. line .. COLORS.RESET)
            elseif string.find(line, "FRIENDLY_BOT") then
                table.insert(out, COLORS.PURPLE .. "[B] " .. line .. COLORS.RESET)
            elseif string.find(line, "ENEMY_PLAYER") then
                table.insert(out, COLORS.ALERT .. "[P] " .. line .. COLORS.RESET)
            elseif string.find(line, "HOSTILE") or string.find(line, "threat") then
                table.insert(out, COLORS.ALERT .. "[!] " .. line .. COLORS.RESET)
            elseif string.find(line, "NEUTRAL") then
                table.insert(out, COLORS.WARNING .. "[-] " .. line .. COLORS.RESET)
            elseif string.find(line, "FRIENDLY") or string.find(line, "questgiver") then
                table.insert(out, COLORS.SUCCESS .. "[+] " .. line .. COLORS.RESET)
            elseif string.find(line, "LOOT") or string.find(line, "dead_lootable") or string.find(line, "chest") then
                table.insert(out, COLORS.ORANGE .. "[$] " .. line .. COLORS.RESET)
            elseif string.find(line, "PLAYER") then
                table.insert(out, COLORS.PURPLE .. "[P] " .. line .. COLORS.RESET)
            else
                table.insert(out, COLORS.LABEL .. line .. COLORS.RESET)
            end
        end
    end

    return table.concat(out, "\n")
end

local function GetMindsetColor(mindset)
    local m = string.upper(tostring(mindset or "IDLE"))
    if m == "COMBAT" then return COLORS.ALERT
    elseif m == "SOCIAL" or m == "FOLLOWING" then return COLORS.SUCCESS
    elseif m == "RESTING" then return COLORS.CYAN
    elseif m == "LOOTING" then return COLORS.ORANGE
    end
    return COLORS.WARNING
end

local function FormatStandingDirectiveValue()
    local sd = BotCache and BotCache.standingDirective or ""
    if sd ~= "" and string.lower(sd) ~= "none" then
        return sd, true
    end
    return "None", false
end

local function FormatNextCommandsValue()
    local nc = BotCache and BotCache.nextCommands or ""
    if nc ~= "" and string.lower(nc) ~= "none" then
        return nc, true
    end
    local qa = BotCache and BotCache.lastQueuedActions or ""
    if qa ~= "" and string.lower(qa) ~= "none" then
        return qa, true
    end
    return "None queued", false
end

local function AppendDirectionContextLines(out)
    local curMindset = string.upper(tostring((BotCache and BotCache.mindset) or "IDLE"))
    table.insert(out, COLORS.LABEL .. "Active Mindset: " .. COLORS.RESET .. GetMindsetColor(curMindset) .. curMindset .. COLORS.RESET)
    local sdVal, sdActive = FormatStandingDirectiveValue()
    table.insert(out, COLORS.LABEL .. "Standing Directive: " .. COLORS.RESET .. (sdActive and COLORS.GOLD or COLORS.MUTED) .. tostring(sdVal) .. COLORS.RESET)
end

local function AppendExecutionHandoffLines(out)
    local nextCmdVal, nextCmdActive = FormatNextCommandsValue()
    table.insert(out, COLORS.SUBHEADER .. "Thinking Direction -> TortoiseBots Execution:" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Next Commands: " .. COLORS.RESET .. (nextCmdActive and COLORS.CYAN or COLORS.MUTED) .. tostring(nextCmdVal) .. COLORS.RESET)
end

-- 5. Format Thoughts, Speech & Overheard Dialogue Stream
local function FormatThoughtsText()
    local out = {}
    table.insert(out, COLORS.HEADER .. "Cognitive Reasoning, Memory & Dialogue Stream" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. string.rep("-", 50) .. COLORS.RESET)

    AppendDirectionContextLines(out)

    -- Real-Time Inner Thought Reasoning
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "[Current Cognitive Reasoning / Thought]:" .. COLORS.RESET)
    table.insert(out, COLORS.VALUE .. "\"" .. tostring(BotCache.thought or "Awaiting companion guidance...") .. "\"" .. COLORS.RESET)
    AppendExecutionHandoffLines(out)
    if (BotCache.model and BotCache.model ~= "" and BotCache.model ~= "Default") or (BotCache.tokenUsage and BotCache.tokenUsage ~= "") then
        table.insert(out, COLORS.LABEL .. "LLM Engine: " .. COLORS.RESET .. COLORS.CYAN .. tostring(BotCache.model or "Default") .. COLORS.RESET ..
                     COLORS.MUTED .. " | Tokens: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache.tokenUsage or "Unavailable") .. COLORS.RESET)
    end

    -- Deep Reasoning / Chain of Thought if available from thinking models (0 extra tokens)
    if BotCache.deepReasoning and BotCache.deepReasoning ~= "" and BotCache.deepReasoning ~= "None" then
        table.insert(out, "\n" .. COLORS.PURPLE .. "[Deep Chain-of-Thought (0 Extra Tokens)]:" .. COLORS.RESET)
        table.insert(out, COLORS.MUTED .. tostring(BotCache.deepReasoning) .. COLORS.RESET)
    end

    -- Companion Spoken Response (via Chatter)
    if BotCache.speech and BotCache.speech ~= "" and BotCache.speech ~= "None" then
        table.insert(out, "\n" .. COLORS.SUCCESS .. "[Companion Spoken Response (Chatter)]:" .. COLORS.RESET)
        table.insert(out, COLORS.CYAN .. "\"" .. tostring(BotCache.speech) .. "\"" .. COLORS.RESET)
    end

    -- Unified Memory & Log Summary
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "[Memory & Log Summary]:" .. COLORS.RESET)
    local memSummary = tostring(BotCache.memorySummary or "")
    if memSummary ~= "" then
        table.insert(out, COLORS.VALUE .. memSummary .. COLORS.RESET)
    else
        table.insert(out, COLORS.MUTED .. "  No memory summary reported yet." .. COLORS.RESET)
    end

    -- Overheard dialogue: only real speech. Server telemetry frames, addon-channel
    -- payloads, localisation dumps and oversized machine blobs are rejected upstream
    -- in RecordChat, so everything listed here is something a player or NPC said.
    table.insert(out, "\n" .. COLORS.HEADER .. "[Overheard Dialogue & Messages]:" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. "  Sources: party / say / yell / whisper / emotes the companion can hear." .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. "  Tags: " .. COLORS.RESET .. COLORS.PURPLE .. "[MASTER]" .. COLORS.RESET ..
                 COLORS.MUTED .. " you, " .. COLORS.RESET .. COLORS.SUCCESS .. "[COMPANION]" .. COLORS.RESET ..
                 COLORS.MUTED .. " active bot, " .. COLORS.RESET .. COLORS.CYAN .. "[PARTY BOT]" .. COLORS.RESET ..
                 COLORS.MUTED .. " group bot, " .. COLORS.RESET .. COLORS.ORANGE .. "[NPC]" .. COLORS.RESET ..
                 COLORS.MUTED .. " world NPC, " .. COLORS.RESET .. COLORS.MUTED .. "[BOT ACK]" .. COLORS.RESET ..
                 COLORS.MUTED .. " reply." .. COLORS.RESET)
    local heard = BotCache.heardLog or {}
    if table.getn(heard) == 0 then
        table.insert(out, COLORS.MUTED .. "  No dialogue overheard yet. Say something in party or say!" .. COLORS.RESET)
    else
        for _, d in ipairs(heard) do
            local shownText = tostring(d.text or "")
            if string.len(shownText) > 200 then
                shownText = string.sub(shownText, 1, 197) .. "..."
            end
            local dChan = tostring(d.channel or "say")
            local chanTag = COLORS.CYAN .. "[" .. string.upper(dChan) .. "]" .. COLORS.RESET
            local pName = string.lower(UnitName("player") or "")
            local sName = string.lower(tostring(d.sender or ""))
            local bName = string.lower(tostring(BotCache.name or ""))
            local isMaster = (sName == pName) or (BotCache.masterName and sName == string.lower(BotCache.masterName))
            local isCompanion = (sName == bName) and (bName ~= "")
            local spkTag
            local senderDisplay = (d.sender and d.sender ~= "" and d.sender ~= "Unknown")
                and tostring(d.sender)
                or tostring((UnitName and UnitName("player")) or "Player")
            if d.isAck or dChan == "ack" then
                spkTag = COLORS.MUTED .. "[BOT ACK] " .. senderDisplay .. COLORS.RESET
            elseif isMaster then
                spkTag = COLORS.PURPLE .. "[MASTER] " .. senderDisplay .. COLORS.RESET
            elseif isCompanion then
                spkTag = COLORS.SUCCESS .. "[COMPANION] " .. senderDisplay .. COLORS.RESET
            elseif string.find(dChan, "npc") or string.find(shownText, "%[NPC%]") then
                spkTag = COLORS.ORANGE .. "[NPC] " .. senderDisplay .. COLORS.RESET
            elseif dChan == "party" or string.find(shownText, "%[PARTY BOT%]") then
                spkTag = COLORS.CYAN .. "[PARTY BOT] " .. senderDisplay .. COLORS.RESET
            else
                spkTag = COLORS.WARNING .. senderDisplay .. COLORS.RESET
            end
            local timeTag = COLORS.MUTED .. "[" .. tostring(d.time or "") .. "]" .. COLORS.RESET
            table.insert(out, timeTag .. " " .. chanTag .. " " .. spkTag .. ": " .. COLORS.VALUE .. shownText .. COLORS.RESET)
        end
    end

    -- Real-Time Thought Timeline (Last 8 entries)
    local thHistory = BotCache.thoughtHistory or {}
    if table.getn(thHistory) > 0 then
        table.insert(out, "\n" .. COLORS.LABEL .. "[Recent Thought Timeline]:" .. COLORS.RESET)
        for i = table.getn(thHistory), 1, -1 do
            local h = thHistory[i]
            if h then
                local mColor = COLORS.WARNING
                local hMindset = tostring(h.mindset or "IDLE")
                if hMindset == "COMBAT" then mColor = COLORS.ALERT
                elseif hMindset == "SOCIAL" then mColor = COLORS.SUCCESS
                elseif hMindset == "RESTING" then mColor = COLORS.CYAN
                end

                local badgeTag = mColor .. "[" .. hMindset .. "]" .. COLORS.RESET
                local hSrc = tostring(h.source or "")
                local hTh = tostring(h.thought or "")
                if hSrc == "ai_tactics" or string.find(hTh, "Tactical routine") or string.find(hTh, "ai_tactics") then
                    badgeTag = COLORS.CYAN .. "[TACTICAL]" .. COLORS.RESET
                elseif hSrc == "owner_action" or string.find(hTh, "Executing ordered tactical action") or string.find(hTh, "owner_action") then
                    badgeTag = COLORS.ORANGE .. "[ACTION]" .. COLORS.RESET
                end

                local timeRange = tostring(h.time or "")
                if h.lastTime and h.lastTime ~= h.time then
                    timeRange = timeRange .. " - " .. tostring(h.lastTime)
                end

                if h.isEncounter and h.actions and table.getn(h.actions) > 1 then
                    local tgtStr = (h.target and h.target ~= "None") and (" on " .. tostring(h.target)) or ""
                    local actCount = h.count or table.getn(h.actions)
                    table.insert(out, COLORS.MUTED .. "[" .. timeRange .. "] " .. COLORS.ALERT .. "[COMBAT ENCOUNTER" .. tgtStr .. "] " .. COLORS.GOLD .. "(" .. actCount .. " actions):" .. COLORS.RESET)
                    for _, act in ipairs(h.actions) do
                        if act then
                            table.insert(out, "    " .. COLORS.MUTED .. "[" .. tostring(act.time or "") .. "] " .. COLORS.RESET .. COLORS.VALUE .. tostring(act.text or "") .. COLORS.RESET)
                        end
                    end
                else
                    local repeatTag = (h.count and h.count > 1) and (" " .. COLORS.GOLD .. "(x" .. h.count .. ")" .. COLORS.RESET) or ""
                    table.insert(out, COLORS.MUTED .. "[" .. timeRange .. "] " .. badgeTag .. " " .. COLORS.VALUE .. tostring(h.thought or "") .. repeatTag .. COLORS.RESET)
                end
                if h.next_commands and h.next_commands ~= "" and string.lower(h.next_commands) ~= "none" then
                    table.insert(out, "    " .. COLORS.LABEL .. "Next Commands: " .. COLORS.RESET .. COLORS.CYAN .. tostring(h.next_commands) .. COLORS.RESET)
                elseif h.queued_actions and h.queued_actions ~= "" then
                    table.insert(out, "    " .. COLORS.LABEL .. "Queued: " .. COLORS.RESET .. COLORS.CYAN .. tostring(h.queued_actions) .. COLORS.RESET)
                end
                local matchedResult = false
                if h.plan_id and h.plan_id ~= "" then
                    local events = BotCache.planEvents or {}
                    for j = table.getn(events), 1, -1 do
                        local ev = events[j]
                        if ev.plan_id == h.plan_id then
                            local labels = {
                                plan_claimed = "Claimed", plan_step_started = "Started",
                                plan_step_completed = "Completed", plan_step_failed = "Failed",
                                plan_interrupted = "Interrupted"
                            }
                            local ocTag = (ev.outcome_code and ev.outcome_code ~= "") and (" [" .. tostring(ev.outcome_code) .. "]") or ""
                            local detail = ev.detail or ""
                            table.insert(out, "    " .. COLORS.LABEL .. "Result: " .. COLORS.RESET .. (labels[ev.kind] or ev.kind) ..
                                " " .. (ev.action_type or "") .. ocTag .. (detail ~= "" and (" - " .. detail) or ""))
                            matchedResult = true
                            break
                        end
                    end
                end
                if not matchedResult and i == table.getn(thHistory) then
                    if BotCache.actionError and BotCache.actionError ~= "" then
                        table.insert(out, "    " .. COLORS.LABEL .. "Result: " .. COLORS.RESET .. COLORS.ALERT .. tostring(BotCache.actionError) .. COLORS.RESET)
                    elseif BotCache.actionResult and BotCache.actionResult ~= "" then
                        table.insert(out, "    " .. COLORS.LABEL .. "Result: " .. COLORS.RESET .. COLORS.SUCCESS .. tostring(BotCache.actionResult) .. COLORS.RESET)
                    elseif BotCache.outcomeCode and BotCache.outcomeCode ~= "" then
                        table.insert(out, "    " .. COLORS.LABEL .. "Result: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache.outcomeCode) .. COLORS.RESET)
                    end
                end
            end
        end
    end

    -- Episodic Memories
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "[Recent Episodic Memories]:" .. COLORS.RESET)
    local mems = BotCache.memories or {}
    if table.getn(mems) == 0 then
        table.insert(out, COLORS.MUTED .. "  No episodic memories logged yet." .. COLORS.RESET)
    else
        for _, m in ipairs(mems) do
            table.insert(out, COLORS.MUTED .. "- " .. COLORS.VALUE .. tostring(m or "") .. COLORS.RESET)
        end
    end

    return table.concat(out, "\n")
end

local function FormatAutopilotText()
    local out = {}
    table.insert(out, COLORS.HEADER .. "Autonomous Autopilot, Travel & Errand Engine" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "2-Pass Navmesh Routing, Multi-Modal Transit & Errand Execution" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. string.rep("-", 50) .. COLORS.RESET)

    local selected = SelectedBot and SelectedBot() or nil
    local selTier = selected and selected.tier and string.lower(tostring(selected.tier)) or ""
    local selState = selected and selected.state and string.lower(tostring(selected.state)) or ""
    local selDoing = selected and selected.doing and tostring(selected.doing) or ""

    -- Bot Profile & Autopilot Status (derive live fallback when [FRIEND_STATE] omits Autopilot:)
    local autoActive
    if BotCache and BotCache.autopilotEnabled and BotCache.autopilotEnabled ~= "" then
        autoActive = string.upper(tostring(BotCache.autopilotEnabled))
    elseif selTier == "enrolled" then
        autoActive = (M and M.active == false) and "STANDBY" or "ACTIVE"
    elseif BotCache and BotCache.autonomyEnabled then
        autoActive = "ACTIVE"
    elseif M and M.active then
        if selTier == "owned" then
            autoActive = "STANDBY"
        else
            autoActive = "ACTIVE"
        end
    else
        autoActive = "INACTIVE"
    end
    local statusCol = (autoActive == "ACTIVE" or autoActive == "ON") and COLORS.SUCCESS
        or (autoActive == "STANDBY" and COLORS.WARNING or COLORS.ALERT)
    table.insert(out, COLORS.LABEL .. "Companion: " .. COLORS.RESET .. COLORS.SUCCESS .. tostring((BotCache and BotCache.name and BotCache.name ~= "" and BotCache.name) or (selected and selected.name) or "Companion") .. COLORS.RESET ..
                 COLORS.MUTED .. " | Autopilot: " .. COLORS.RESET .. statusCol .. tostring(autoActive) .. COLORS.RESET)
    local goalState = AFGetGoalState and AFGetGoalState() or nil
    local isAutonomyActive = (goalState and goalState.enabled) or (BotCache and BotCache.autonomyEnabled) or (autoActive == "ACTIVE" or autoActive == "ON")
    if isAutonomyActive then
        table.insert(out, COLORS.SUCCESS .. "Autonomy Mode: FREE-ROAM (Autonomous until recalled)" .. COLORS.RESET)
    end

    local tier = tostring((BotCache and BotCache.autopilotTier and BotCache.autopilotTier ~= "" and BotCache.autopilotTier)
        or (selTier ~= "" and selTier)
        or "foreground")
    local tierCol = (tier == "foreground" or tier == "enrolled") and COLORS.SUCCESS
        or ((tier == "background" or tier == "companion") and COLORS.CYAN or COLORS.MUTED)
    local autoState = tostring((BotCache and BotCache.autopilotState and BotCache.autopilotState ~= "" and BotCache.autopilotState)
        or (selState ~= "" and selState)
        or ((BotCache and (BotCache.combat == "IN COMBAT" or BotCache.combat == "In Combat")) and "fighting")
        or ((BotCache and BotCache.autonomyEnabled) and "active")
        or "idle")
    table.insert(out, COLORS.LABEL .. "Tier: " .. COLORS.RESET .. tierCol .. string.upper(tier) .. COLORS.RESET ..
                 COLORS.MUTED .. " | State: " .. COLORS.RESET .. COLORS.WARNING .. autoState .. COLORS.RESET)

    local doing = tostring((BotCache and BotCache.doing and BotCache.doing ~= "" and BotCache.doing)
        or (selDoing ~= "" and selDoing)
        or (BotCache and BotCache.activeAction and BotCache.activeAction ~= "" and BotCache.activeAction ~= "None" and BotCache.activeAction)
        or "Normal companion play")
    table.insert(out, COLORS.LABEL .. "Current Task: " .. COLORS.RESET .. COLORS.VALUE .. doing .. COLORS.RESET)

    -- Travel & Routing Telemetry
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "[Multi-Modal Travel & Navmesh Routing]:" .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Transit Engine: " .. COLORS.RESET .. COLORS.CYAN .. "2-Pass Navmesh + Boat/Zeppelin/Taxi Graph" .. COLORS.RESET)
    if BotCache.routeDest and BotCache.routeDest ~= "" and BotCache.routeDest ~= "None" then
        table.insert(out, COLORS.LABEL .. "Route Destination: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache.routeDest) .. COLORS.RESET)
        table.insert(out, COLORS.LABEL .. "Travel Mode: " .. COLORS.RESET .. COLORS.GOLD .. tostring(BotCache.travelMode or "Walking") .. COLORS.RESET)
    else
        table.insert(out, COLORS.MUTED .. "  No cross-zone route currently in progress." .. COLORS.RESET)
    end

    -- Errand & Order Tracking
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "[Active Errand & Order Execution]:" .. COLORS.RESET)
    if BotCache.errandType and BotCache.errandType ~= "" and BotCache.errandType ~= "None" then
        table.insert(out, COLORS.LABEL .. "Errand: " .. COLORS.RESET .. COLORS.PURPLE .. tostring(BotCache.errandType) .. COLORS.RESET ..
                     COLORS.MUTED .. " | Target: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache.errandTarget or "-") .. COLORS.RESET)
        table.insert(out, COLORS.LABEL .. "Progress: " .. COLORS.RESET .. COLORS.SUCCESS .. tostring(BotCache.errandProgress or "In Progress") .. COLORS.RESET)
    else
        table.insert(out, COLORS.MUTED .. "  No errand active. Bot obeys owner commands and native goals." .. COLORS.RESET)
    end

    -- Commands & Monitor Bridge
    table.insert(out, "\n" .. COLORS.HEADER .. "[Tactical Commands & Multi-Bot Monitor]:" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. "  Supported Server Commands:" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "    .azerothfriend autopilot <name> on|off|auto|status" .. COLORS.RESET .. COLORS.MUTED .. " - Manage autopilot mode" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "    .azerothfriend bot <name> status|follow|stay|attack|stop" .. COLORS.RESET .. COLORS.MUTED .. " - Queue owned bot action" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "    .azerothfriend inspect <name>" .. COLORS.RESET .. COLORS.MUTED .. " - Dispatch live telemetry" .. COLORS.RESET)
    table.insert(out, "\n" .. COLORS.GOLD .. "  >> Type |cFFFFFFFF/afmonitor|r or |cFFFFFFFF/afm|r to open the Full Radar & Camera Monitor! <<" .. COLORS.RESET)

    return table.concat(out, "\n")
end

-- 8. Format Planner & AI Decision Engine (Master Tab 8)
local function FormatPlannerText()
    local out = {}
    if AFFormatPlannerDiagnosticsText and M.selected then
        table.insert(out, AFFormatPlannerDiagnosticsText(M.selected, true))
    end
    table.insert(out, COLORS.HEADER .. "Planner & Travel" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "Compound multi-action planning, thinking protocol and token telemetry" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. string.rep("-", 50) .. COLORS.RESET)

    table.insert(out, COLORS.LABEL .. "AI Model: " .. COLORS.RESET .. COLORS.SUCCESS .. tostring(BotCache and BotCache.model or "Default") .. COLORS.RESET)
    local tok = (BotCache and BotCache.lastTokens) or {}
    if tok.total ~= nil then
        table.insert(out, COLORS.LABEL .. "Last Planning Tokens: " .. COLORS.RESET .. COLORS.VALUE .. tok.total .. COLORS.RESET ..
                     COLORS.MUTED .. " (Prompt: " .. tok.prompt .. " | Output: " .. tok.completion .. " | Reasoning: " .. tok.reasoning .. ")" .. COLORS.RESET)
    else
        table.insert(out, "Last Planning Tokens: unavailable")
    end
    table.insert(out, COLORS.LABEL .. "Reported Session Usage: " .. COLORS.RESET .. COLORS.VALUE .. (BotCache and BotCache.sessionTokens or 0) .. " tokens" .. COLORS.RESET ..
                 COLORS.MUTED .. " across " .. (BotCache and BotCache.sessionCalls or 0) .. " replies with usage data" .. COLORS.RESET)
    local actLvl = (BotCache and BotCache.activityLevel) or "NORMAL"
    table.insert(out, COLORS.LABEL .. "Activity Velocity: " .. COLORS.RESET ..
                 (actLvl == "HIGH" and (COLORS.ALERT .. "HIGH ACTIVITY SPIKE" .. COLORS.RESET) or
                 (actLvl == "ELEVATED" and (COLORS.WARNING .. "ELEVATED" .. COLORS.RESET) or
                 (COLORS.SUCCESS .. "NORMAL" .. COLORS.RESET))) ..
                 COLORS.MUTED .. " (" .. (BotCache and BotCache.activityReason or "Normal activity rate") .. ")" .. COLORS.RESET)

    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Active Plan Context:" .. COLORS.RESET)
    AppendDirectionContextLines(out)
    AppendExecutionHandoffLines(out)
    table.insert(out, COLORS.LABEL .. "Plan ID: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache and BotCache.planId or "None") .. COLORS.RESET ..
                 COLORS.MUTED .. " | Trigger Event: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache and BotCache.triggerEvent or "None") .. COLORS.RESET)
    table.insert(out, COLORS.LABEL .. "Authority: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache and BotCache.actionAuthority or "unknown") .. COLORS.RESET ..
                 COLORS.MUTED .. " | Binding: " .. COLORS.RESET .. COLORS.VALUE .. tostring(BotCache and BotCache.actionBinding or "unknown") .. COLORS.RESET)

    table.insert(out, "\n" .. FormatFastBrainSection())
    table.insert(out, "\n" .. FormatStrategiesAndConsensusSection())

    table.insert(out, "\n" .. FormatAutopilotText())

    return table.concat(out, "\n")
end

-- 9. Format Events, Interceptions & Activity Diary (Master Tab 9)
local function FormatEventsText()
    local out = {}
    table.insert(out, COLORS.HEADER .. "Event Stream, Interceptions & Activity Diary" .. COLORS.RESET)
    table.insert(out, COLORS.CYAN .. "Audit log of player commands, sensory perceptions, and chat error suppressions" .. COLORS.RESET)
    table.insert(out, COLORS.MUTED .. string.rep("-", 50) .. COLORS.RESET)

    -- Plan Step Lifecycle Events (server-published plan_step_* / plan_interrupted)
    local inspectorState = AFGetInspectorState and M.selected and AFGetInspectorState(M.selected)
    local hasInspectorEvents = inspectorState and inspectorState.events and table.getn(inspectorState.events) > 0 and AFFormatActionResultsText
    local hasPlanEvents = BotCache and BotCache.planEvents and table.getn(BotCache.planEvents) > 0
    if hasInspectorEvents then
        table.insert(out, AFFormatActionResultsText(M.selected))
    end
    if hasPlanEvents then
        for i = table.getn(BotCache.planEvents), 1, -1 do
            local ev = BotCache.planEvents[i]
            if type(ev) == "table" and ev.kind and ev.kind ~= "" then
                local kCol = COLORS.VALUE
                if ev.kind == "plan_step_started" then kCol = COLORS.CYAN
                elseif ev.kind == "plan_step_completed" then kCol = COLORS.SUCCESS
                elseif ev.kind == "plan_step_failed" then kCol = COLORS.ALERT
                elseif ev.kind == "plan_interrupted" then kCol = COLORS.ORANGE
                end
                local prefix = (ev.seq and ev.seq > 0) and ("#" .. tostring(ev.seq) .. " ") or ""
                local line = COLORS.MUTED .. "  [" .. prefix .. (ev.time or "recent") .. "] " .. COLORS.RESET .. kCol .. ev.kind .. COLORS.RESET
                if ev.action_type and ev.action_type ~= "" then
                    line = line .. COLORS.VALUE .. " " .. tostring(ev.action_type) .. COLORS.RESET
                end
                if ev.plan_id and ev.plan_id ~= "" then
                    local stepTag = (ev.step_index ~= nil) and (":" .. tostring(ev.step_index)) or ""
                    line = line .. COLORS.MUTED .. " (plan " .. tostring(ev.plan_id) .. stepTag .. ")" .. COLORS.RESET
                end
                if ev.outcome_code and ev.outcome_code ~= "" then
                    line = line .. COLORS.MUTED .. " [" .. tostring(ev.outcome_code) .. "]" .. COLORS.RESET
                end
                if ev.detail and ev.detail ~= "" then
                    line = line .. COLORS.MUTED .. " - " .. tostring(ev.detail) .. COLORS.RESET
                end
                table.insert(out, line)
            end
        end
    elseif not hasInspectorEvents then
        table.insert(out, COLORS.MUTED .. "  No plan step lifecycle events received yet." .. COLORS.RESET)
    end

    -- Command & System Responses (captured from chat into addon)
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Command & System Responses (Addon-Only):" .. COLORS.RESET)
    if BotCache and BotCache.commandHistory and table.getn(BotCache.commandHistory) > 0 then
        for i = table.getn(BotCache.commandHistory), 1, -1 do
            local cmd = BotCache.commandHistory[i]
            local tagCol = (string.lower(cmd.tag or "") == "denied") and COLORS.ALERT or COLORS.CYAN
            table.insert(out, COLORS.MUTED .. "  [" .. (cmd.time or "recent") .. "] " .. COLORS.RESET ..
                tagCol .. "[" .. tostring(cmd.tag or "Command") .. "] " .. COLORS.RESET ..
                COLORS.VALUE .. tostring(cmd.text or "") .. COLORS.RESET)
        end
    else
        table.insert(out, COLORS.MUTED .. "  No command responses captured yet." .. COLORS.RESET)
    end

    -- Intercepted Errors
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Suppressed Action Errors (Protected from Chat Spam):" .. COLORS.RESET)
    if BotCache and BotCache.errorHistory and table.getn(BotCache.errorHistory) > 0 then
        for _, err in ipairs(BotCache.errorHistory) do
            table.insert(out, COLORS.ALERT .. "  [BLOCKED] " .. COLORS.RESET .. COLORS.VALUE ..
                tostring(type(err) == "table" and err.error or err) .. COLORS.RESET)
        end
    elseif BotCache and BotCache.lastActionError and BotCache.lastActionError ~= "" then
        table.insert(out, COLORS.ALERT .. "  [BLOCKED] " .. COLORS.RESET .. COLORS.VALUE .. BotCache.lastActionError .. COLORS.RESET ..
                     COLORS.MUTED .. " (" .. (BotCache.lastActionErrorTime or "recent") .. " | " .. (BotCache.errorCount or 1) .. "x)" .. COLORS.RESET)
    else
        table.insert(out, COLORS.MUTED .. "  No errors suppressed. All actions clean." .. COLORS.RESET)
    end

    if M.pageData and M.pageData["events"] then
        table.insert(out, "\n" .. COLORS.SUBHEADER .. "Server Progress Diary:" .. COLORS.RESET)
        table.insert(out, M.pageData["events"])
    end

    -- Prompt & Response Trace ([FRIEND_TRACE])
    table.insert(out, "\n" .. COLORS.SUBHEADER .. "Prompt & Response Trace:" .. COLORS.RESET)
    local tBracket = tostring((BotCache and BotCache.traceBracket) or "")
    local tTokens = tonumber(BotCache and BotCache.traceTokens) or 0
    local tSteps = tostring((BotCache and BotCache.traceSteps) or "")
    local tRejected = tostring((BotCache and BotCache.traceRejected) or "")
    local tResponse = tostring((BotCache and BotCache.traceResponse) or "")
    if tBracket == "" and tTokens == 0 and tSteps == "" and tRejected == "" and tResponse == "" then
        table.insert(out, COLORS.MUTED .. "  No prompt/response trace received yet." .. COLORS.RESET)
    else
        table.insert(out, COLORS.LABEL .. "  Bracket: " .. COLORS.RESET .. COLORS.VALUE .. (tBracket ~= "" and tBracket or "unknown") .. COLORS.RESET ..
                     COLORS.MUTED .. " | Tokens: " .. COLORS.RESET .. COLORS.CYAN .. tostring(tTokens) .. COLORS.RESET)
        table.insert(out, COLORS.LABEL .. "  Steps: " .. COLORS.RESET .. COLORS.VALUE .. (tSteps ~= "" and tSteps or "none") .. COLORS.RESET)
        local rejLower = string.lower(tRejected)
        local rejCol = (tRejected ~= "" and rejLower ~= "none" and tRejected ~= "0") and COLORS.ALERT or COLORS.MUTED
        table.insert(out, COLORS.LABEL .. "  Rejected: " .. COLORS.RESET .. rejCol .. (tRejected ~= "" and tRejected or "none") .. COLORS.RESET)
        table.insert(out, COLORS.LABEL .. "  Response: " .. COLORS.RESET .. COLORS.VALUE .. (tResponse ~= "" and tResponse or "none") .. COLORS.RESET)
    end

    return table.concat(out, "\n")
end

-- Refresh Master Frame and floating frames
RefreshMasterTab = function()
    -- Update floating panels if shown
    if AzerothFriendThoughtFrame and AzerothFriendThoughtFrame:IsShown() then
        SetContainerText(AzerothFriendThoughtFrameHTML, FormatThoughtsText())
    end
    if AzerothFriendStateFrame and AzerothFriendStateFrame:IsShown() then
        SetContainerText(AzerothFriendStateFrameHTML, FormatContextText())
    end
    if AzerothFriendActionFrame and AzerothFriendActionFrame:IsShown() then
        SetContainerText(AzerothFriendActionFrameHTML, FormatActionsText())
    end
    if AzerothFriendEnvFrame and AzerothFriendEnvFrame:IsShown() then
        SetContainerText(AzerothFriendEnvFrameHTML, FormatSurroundingsText())
    end
    if AzerothFriendMemoryFrame and AzerothFriendMemoryFrame:IsShown() then
        SetContainerText(AzerothFriendMemoryFrameHTML, FormatMindsetDebugText())
    end

    if not AzerothFriendMasterFrame then return end
    if cardIcon then UpdateBotCard() end

    local s = GetSettings()
    local tab = s.activeTab or 1
    if tab == 2 or tab == 4 or tab == 10 then
        tab = 1
    elseif tab == 6 then
        tab = 3
    elseif tab == 7 or tab == 9 then
        tab = 8
    elseif tab ~= 1 and tab ~= 3 and tab ~= 5 and tab ~= 8 then
        tab = 1
    end
    s.activeTab = tab

    -- Reset button highlights
    for i = 1, 10 do
        local btn = getglobal("AzerothFriendMasterTab" .. i)
        if btn then
            if i == tab then
                btn:LockHighlight()
            else
                btn:UnlockHighlight()
            end
        end
    end
    -- Update Title & Thinking Bracket
    if AzerothFriendMasterFrameTitle then
        local title = "AzerothFriend"
        if BotCache.name ~= "" then
            title = title .. ": " .. BotCache.name .. " (" .. (BotCache.mindset or "IDLE") .. ") | " .. FormatTokenHeadline()
        end
        AzerothFriendMasterFrameTitle:SetText(title)
    end
    UpdateThinkingButton()

    if modeStatusText then
        modeStatusText:SetText(FormatModeStatusSummary())
    end

    -- Render active tab content
    if AzerothFriendMasterContentBg then AzerothFriendMasterContentBg:Show() end
    if AzerothFriendActionsPanel then AzerothFriendActionsPanel:Hide() end
    if AzerothFriendPartyPanel then AzerothFriendPartyPanel:Hide() end
    if tab == 5 then
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:Hide() end
        if AzerothFriendApiPanel then AzerothFriendApiPanel:Show() end
        RefreshBotApiPanel()
    else
        if AzerothFriendApiPanel then AzerothFriendApiPanel:Hide() end
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:Show() end
        if tab == 1 then
            SetContainerText(AzerothFriendMasterHTML, FormatOverviewText() .. "\n\n" .. FormatContextText() .. "\n\n" .. FormatSurroundingsText())
        elseif tab == 3 then
            SetContainerText(AzerothFriendMasterHTML, FormatMindsetDebugText() .. "\n\n" .. FormatThoughtsText())
        elseif tab == 8 then
            SetContainerText(AzerothFriendMasterHTML, FormatPlannerText() .. "\n\n" .. FormatActionsText() .. "\n\n" .. FormatEventsText())
        end
    end
end

-- Coalesce routine telemetry bursts. Context and thoughts can repaint immediately.
local refreshQueued = false
local refreshElapsed = 0
RequestRefresh = function(immediate)
    if M and M.autoRefresh == false then return end
    if immediate then
        refreshQueued, refreshElapsed = false, 0
        RefreshMasterTab()
        return
    end
    refreshQueued = true
end

-- ----------------------------------------------------------------------------
-- Packet Processing
-- ----------------------------------------------------------------------------

local function UpdateTokenVelocity(now)
    local calls = BotCache.callTimestamps
    local tokensLastMin = 0
    for i = table.getn(calls), 1, -1 do
        if now - calls[i].time >= 60 then
            table.remove(calls, i)
        else
            tokensLastMin = tokensLastMin + calls[i].tokens
        end
    end
    local callsLastMin = table.getn(calls)
    local lastCall = calls[callsLastMin]
    BotCache.activityLevel = "NORMAL"
    local reason = "Normal"
    if (lastCall and lastCall.tokens > 3000) or tokensLastMin > 5000 or callsLastMin >= 5 then
        BotCache.activityLevel, reason = "HIGH", "Spike"
    elseif tokensLastMin > 2500 or callsLastMin >= 3 then
        BotCache.activityLevel, reason = "ELEVATED", "Elevated"
    end
    BotCache.activityReason = string.format("%s: %d tok/min (%d calls/min)", reason, tokensLastMin, callsLastMin)
end

local function UpdateCognitiveField(key, value, countTokens)
    if key == "thought" then BotCache.thought = value
    elseif key == "model" then BotCache.model = value
    elseif key == "thinkingcadence" or key == "cadence" then BotCache.thinkingCadence = NormalizeThinkingBracket(value)
    elseif key == "deepreasoning" or key == "reasoning" or key == "deep" then BotCache.deepReasoning = value
    elseif key == "nextprompt" then BotCache.nextPrompt = value
    elseif key == "nextcommands" then BotCache.nextCommands = value
    elseif key == "standingdirective" then BotCache.standingDirective = value
    elseif key == "suggested" or key == "suggestedactions" then BotCache.suggestedActions = value
    elseif key == "next" or key == "nextaction" then BotCache.nextAction = value
    elseif key == "actions" or key == "queuedactions" then BotCache.lastQueuedActions = value
    elseif key == "event" or key == "triggerevent" then BotCache.triggerEvent = value ~= "" and value or "None"
    elseif key == "plan" or key == "planid" then BotCache.planId = value ~= "" and value or "None"
    elseif key == "activityreason" then BotCache.activityReason = value
    elseif key == "activity" or key == "activitylevel" then
        local level = string.upper(value)
        if string.find(level, "HIGH") or string.find(level, "SPIKE") then
            BotCache.activityLevel = "HIGH"
        elseif string.find(level, "ELEVATED") then
            BotCache.activityLevel = "ELEVATED"
        elseif string.find(level, "NORMAL") then
            BotCache.activityLevel = "NORMAL"
        end
    elseif key == "tokens" or key == "tokenusage" then
        BotCache.tokenUsage = value
        BotCache.tokens = value
        local lower = string.lower(value)
        local total = tonumber(AF_Match(lower, "total=(%d+)")) or tonumber(AF_Match(value, "^(%d+)$"))
        BotCache.lastTokens = nil
        if total then
            BotCache.lastTokens = {
                prompt = tonumber(AF_Match(lower, "p=(%d+)")) or 0,
                completion = tonumber(AF_Match(lower, "c=(%d+)")) or 0,
                reasoning = tonumber(AF_Match(lower, "r=(%d+)")) or 0,
                total = total,
            }
            if countTokens then
                BotCache.sessionTokens = BotCache.sessionTokens + total
                BotCache.sessionCalls = BotCache.sessionCalls + 1
                local now = GetTime()
                table.insert(BotCache.callTimestamps, { time = now, tokens = total })
                UpdateTokenVelocity(now)
            end
        end
    else
        return false
    end
    return true
end

local function RecordPlanEvent(ev)
    if type(ev) ~= "table" then return end
    local kind = tostring(ev.kind or "")
    if kind == "" then return end
    local seq = tonumber(ev.seq) or 0
    if seq > 0 and seq <= (BotCache.lastPlanEventSeq or 0) then
        return
    end
    if seq > 0 then
        BotCache.lastPlanEventSeq = seq
    end
    if not BotCache.planEvents then BotCache.planEvents = {} end
    local entry = {
        seq = seq,
        time = ev.time or date("%H:%M:%S"),
        kind = kind,
        outcome_code = tostring(ev.outcome_code or ""),
        action_type = tostring(ev.action_type or ""),
        plan_id = tostring(ev.plan_id or ""),
        step_index = ev.step_index,
        control_revision = ev.control_revision,
        detail = tostring(ev.detail or ""),
    }
    if entry.outcome_code ~= "" then
        BotCache.outcomeCode = entry.outcome_code
    end
    table.insert(BotCache.planEvents, entry)
    while table.getn(BotCache.planEvents) > 16 do
        table.remove(BotCache.planEvents, 1)
    end
end

local function StripColorCodes(text)
    if type(text) ~= "string" then return "" end
    local clean = string.gsub(text, "|c%x%x%x%x%x%x%x%x", "")
    clean = string.gsub(clean, "|r", "")
    clean = string.gsub(string.gsub(clean, "^%s+", ""), "%s+$", "")
    return clean
end

local function IsAzerothFriendSystemLine(msg)
    local clean = StripColorCodes(msg)
    if clean == "" then return false end
    if AF_Match(clean, "^Azeroth Friend %[.-%]:") then return true end
    if AF_Match(clean, "^Azeroth Friend %[Memory%]%s*[^:]+:") then return true end
    if AF_Match(clean, "^Azeroth Friend %[Personality Presets%]:") then return true end
    if AF_Match(clean, "^Azeroth Friend Bots:") or AF_Match(clean, "^Azeroth Friend Bots %(%d+%):") then return true end
    return false
end

local function RecordCommandNotice(tag, text)
    if not BotCache then return end
    local cleanTag = tostring(tag or "Command")
    local cleanText = StripColorCodes(text or "")
    if cleanText == "" then return end
    local nowStr = date("%H:%M:%S")
    local entry = "[" .. cleanTag .. "] " .. cleanText
    BotCache.lastCommandNotice = entry
    BotCache.lastCommandNoticeTime = nowStr
    if not BotCache.commandHistory then BotCache.commandHistory = {} end
    table.insert(BotCache.commandHistory, {
        time = nowStr,
        tag = cleanTag,
        text = cleanText,
    })
    while table.getn(BotCache.commandHistory) > 20 do
        table.remove(BotCache.commandHistory, 1)
    end
end

local function ProcessMessage(msg)
    if type(msg) ~= "string" then return false end
    -- Shadow for the rest of this function: telemetry-driven repaints are coalesced.
    local function RefreshMasterTab()
        RequestRefresh()
    end
    if AF_Match(msg, "^Azeroth Friend Bots: none verified") then
        M.allowed = true
        M.denied = nil
        M.rosterKnown = true
        M.bots = {}
        M.requestedBotName = nil
        M.requestedBotUntil = 0
        M.sysRosterPending = nil
        ClearSelectedBot()
        if RefreshRosterList then RefreshRosterList() end
        if UpdateBotCard then UpdateBotCard() end
        if UpdateServerState then UpdateServerState() end
        return true
    end

    local controlBot, controlState = AF_Match(msg, "^Azeroth Friend %[Control%]: (%S+) %-> (.+)%.$")
    if controlBot and BotCache.name and string.lower(controlBot) == string.lower(BotCache.name) then
        local isAuto = (string.lower(controlState or "") == "full automation")
        BotCache.controlPending = nil
        BotCache.claimed = isAuto and "RELEASED" or "CLAIMED"
        BotCache.autonomyEnabled = isAuto
        if isAuto then BotCache.actionMode = "automatic" end
        local goal = AFGetGoalState and AFGetGoalState()
        if goal then goal.enabled = isAuto end
        RecordCommandNotice("Control", controlBot .. " -> " .. controlState)
        if UpdateBotCard then UpdateBotCard() end
        if RefreshMasterTab then RefreshMasterTab() end
        return false
    end

    local modeBot, confirmedMode = AF_Match(msg, "^Azeroth Friend %[Mode%]: (%S+) %-> (%a+)$")
    if modeBot and BotCache.name and string.lower(modeBot) == string.lower(BotCache.name) then
        BotCache.actionMode = string.lower(confirmedMode)
        RecordCommandNotice("Mode", modeBot .. " -> " .. confirmedMode)
        if RefreshMasterTab then RefreshMasterTab() end
        return false
    end

    if AF_Match(msg, "^Azeroth Friend %[Denied%]:") then
        M.requestedBotName = nil
        M.requestedBotUntil = 0
        local deniedBody = AF_Match(StripColorCodes(msg), "^Azeroth Friend %[Denied%]:%s*(.+)$") or msg
        RecordCommandNotice("Denied", deniedBody)
        if BotCache then
            BotCache.controlPending = nil
            BotCache.lastActionError = msg
            BotCache.lastActionErrorTime = date("%H:%M:%S")
        end
        if UpdateBotCard then UpdateBotCard() end
        if RefreshMasterTab then RefreshMasterTab() end
        return false
    end

    local cleanSysMsg = StripColorCodes(msg)
    local cmdTag, cmdBody = AF_Match(cleanSysMsg, "^Azeroth Friend %[([^%]]+)%]:%s*(.+)$")
    if cmdTag and cmdBody then
        RecordCommandNotice(cmdTag, cmdBody)
        if UpdateBotCard then UpdateBotCard() end
        if RefreshMasterTab then RefreshMasterTab() end
        return true
    end

    local memBot, memBody = AF_Match(cleanSysMsg, "^Azeroth Friend %[Memory%]%s*([^:]+):%s*(.+)$")
    if memBot and memBody then
        RecordCommandNotice("Memory: " .. memBot, memBody)
        if RefreshMasterTab then RefreshMasterTab() end
        return true
    end

    local expectedBotsCount = AF_Match(msg, "^Azeroth Friend Bots %((%d+)%):")
    if expectedBotsCount then
        M.sysRosterPending = { expected = tonumber(expectedBotsCount) or 0, list = {} }
        M.allowed = true
        M.denied = nil
        return true
    end

    if M.sysRosterPending then
        local bname, balive, bcombat = AF_Match(msg, "^ %- ([^%[]+) %[([^,]+), ([^%]]+)%]$")
        if bname then
            local st = "idle"
            if balive == "Dead" then
                st = "dead"
            elseif bcombat == "Combat" then
                st = "fighting"
            end
            local existing = nil
            for _, eb in ipairs(M.bots) do
                if eb.name == bname and tonumber(eb.guid) then
                    existing = eb
                    break
                end
            end
            if existing then
                existing.state = st
                table.insert(M.sysRosterPending.list, existing)
            else
                table.insert(M.sysRosterPending.list, {
                    guid = bname,
                    name = bname,
                    level = 60,
                    class = 1,
                    zone = "In World",
                    tier = "owned",
                    state = st,
                    doing = ""
                })
            end
            if table.getn(M.sysRosterPending.list) >= M.sysRosterPending.expected then
                M.bots = M.sysRosterPending.list
                M.sysRosterPending = nil
                M.rosterKnown = true
                if M.requestedBotName then
                    local reqLower = string.lower(M.requestedBotName)
                    for _, b in ipairs(M.bots) do
                        if string.lower(b.name or "") == reqLower then
                            SelectBot(b.guid)
                            break
                        end
                    end
                end
                if (not M.selected or not BotByGuid(M.selected)) and table.getn(M.bots) > 0 then
                    SelectBot(M.bots[1].guid)
                end
                if RefreshRosterList then RefreshRosterList() end
                if UpdateBotCard then UpdateBotCard() end
                if UpdateServerState then UpdateServerState() end
                RefreshMasterTab()
            end
            return true
        else
            M.sysRosterPending = nil
        end
    end

    if AF_Match(msg, "^Azeroth Friend Monitor: ROSTER|") then
        local payload = string.sub(msg, 25)
        local incoming = {}
        local idx = 0
        for part in string.gfind(payload, "([^|]+)") do
            local bname, balive, bcombat = AF_Match(part, "^([^:]+):([01]):([01])$")
            if bname then
                idx = idx + 1
                local st = "idle"
                if balive == "0" then
                    st = "dead"
                elseif bcombat == "1" then
                    st = "fighting"
                end
                table.insert(incoming, {
                    guid = bname,
                    name = bname,
                    level = 60,
                    class = 1,
                    zone = "In World",
                    tier = "foreground",
                    state = st,
                    doing = ""
                })
            end
        end
        M.allowed = true
        M.bots = incoming
        if (not M.selected or not BotByGuid(M.selected)) and table.getn(M.bots) > 0 then
            SelectBot(M.bots[1].guid)
        end
        if RefreshRosterList then RefreshRosterList() end
        if UpdateBotCard then UpdateBotCard() end
        if UpdateServerState then UpdateServerState() end
        RefreshMasterTab()
        return true
    end

    if AF_Match(msg, "^%[AF1%] ") then
        local decoded = AFDecodePacket and AFDecodePacket(msg)
        if decoded then ProcessMessage(decoded) end
        return true
    end
    -- Server envelopes identify even raw surroundings/history packets. Legacy
    -- named packets remain supported while the server awaits its next rebuild.
    local guid, name, body = AF_Match(msg, "^%[AFBOT (%d+) ([^%]]+)%] (.*)$")
    local packetName = name or AF_Match(msg, "^%[FRIEND_%u+%]%s*Bot:%s*([^|\r\n]+)") or
        AF_Match(msg, "^%[FRIEND_STATE%]%s*Name:%s*([^|\r\n]+)") or AF_Match(msg, '"bot"%s*:%s*"([^"]+)"')
    packetName = packetName or AF_Match(msg, "|[Bb]ot:%s*([^|\r\n]+)") or AF_Match(msg, "|bot=([^|\r\n]+)")
    if packetName then packetName = Trim(packetName) end
    local innerMsg = body or msg
    local isInspectorPacket = AF_Match(innerMsg, "^%[FRIEND_GEAR%]") or
        AF_Match(innerMsg, "^%[FRIEND_BAGS%]") or
        AF_Match(innerMsg, "^%[FRIEND_CRAFT%]") or
        AF_Match(innerMsg, "^%[FRIEND_CHOICES%]") or
        AF_Match(innerMsg, "^%[FRIEND_PLANNER_DIAG%]") or
        AF_Match(innerMsg, "^%[FRIEND_RESULTS%]") or
        AF_Match(innerMsg, "^%[FRIEND_AIMMO%]")
    if M.selectedName and packetName and packetName ~= M.selectedName and packetName ~= M.requestedBotName then
        if isInspectorPacket and AFProcessExtension then
            AFProcessExtension(msg)
        end
        return true
    end
    if body then
        msg = body
        if M.requestedBotName and name == M.requestedBotName then
            local listed = BotByGuid(guid)
            if listed then
                SelectBot(listed.guid)
            else
                M.listAt = 0
                if M.selectedName and M.selectedName ~= name then
                    return true
                end
                BotCache.guid, BotCache.name = guid, name
            end
        elseif not M.selectedName or M.selectedName == name then
            BotCache.guid, BotCache.name = guid, name
        end
    end
    -- FRIEND_GOAL frames belong to the dedicated handler below: it clears the Suggest
    -- thinking locks, mirrors the payload into BotCache, and calls AFProcessExtension
    -- itself for the goal panel. Letting the extension consume the frame here made that
    -- handler unreachable, so a delivered suggestion never unlocked the Suggest button.
    if AFProcessExtension and not AF_Match(msg, "^%[FRIEND_GOAL%]") and not AF_Match(msg, "^%[FRIEND_GEAR%]") and AFProcessExtension(msg) then
        -- Goal/autonomy telemetry also drives the HUD switch, so repaint the master frame.
        RefreshMasterTab()
        return true
    end

    -- 1. [FRIEND_STATE]
    if AF_Match(msg, "^%[FRIEND_STATE%]") then
        local raw = string.gsub(string.sub(msg, 15), "^%s+", "")
        local sawEffectiveMode = false
        local sawModeReason = false
        BotCache.life, BotCache.comboPoints, BotCache.casting = nil, nil, nil
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.*)$")
            if k and v then
                local kl = string.lower(Trim(k))
                local vt = Trim(v)
                if kl == "name" and vt ~= "" then BotCache.name = vt
                elseif kl == "guid" and vt ~= "" then BotCache.guid = vt
                elseif kl == "race" and vt ~= "" then BotCache.race = vt
                elseif kl == "class" and vt ~= "" then BotCache.class = CLASS_FILES[tonumber(vt)] or vt
                elseif kl == "level" and vt ~= "" then BotCache.level = tonumber(vt) or BotCache.level
                elseif kl == "health" and vt ~= "" then BotCache.health = vt
                elseif kl == "power" and vt ~= "" then BotCache.power = vt
                elseif kl == "zone" and vt ~= "" then BotCache.zone = vt
                elseif kl == "subzone" and vt ~= "" then BotCache.subzone = vt
                elseif kl == "coordinates" and vt ~= "" then BotCache.coords = vt
                elseif kl == "combat" and vt ~= "" then BotCache.combat = vt
                elseif kl == "target" and vt ~= "" then BotCache.target = vt
                elseif kl == "spellbook" and vt ~= "" then BotCache.spellbook = vt
                elseif kl == "casting" and vt ~= "" then BotCache.casting = vt
                elseif kl == "life" and vt ~= "" then BotCache.life = vt
                elseif kl == "combo" then BotCache.comboPoints = tonumber(vt)
                elseif kl == "actionmode" then BotCache.actionMode = string.lower(vt)
                elseif kl == "effectivemode" then
                    sawEffectiveMode = true
                    BotCache.effectiveMode = string.lower(vt)
                elseif kl == "modereason" then
                    sawModeReason = true
                    BotCache.modeReason = vt
                elseif kl == "autopilot" and vt ~= "" then BotCache.autopilotEnabled = string.upper(vt)
                elseif kl == "tier" and vt ~= "" then BotCache.autopilotTier = string.lower(vt)
                elseif kl == "doing" and vt ~= "" then BotCache.doing = vt
                elseif kl == "state" and vt ~= "" then BotCache.autopilotState = string.lower(vt)
                elseif kl == "errand" and vt ~= "" then BotCache.errandType = vt
                end
            end
        end
        if not sawEffectiveMode then BotCache.effectiveMode = "" end
        if not sawModeReason then BotCache.modeReason = "" end
        RefreshMasterTab()
        if RefreshRosterList then RefreshRosterList() end
        return true

    elseif AF_Match(msg, "^%[FRIEND_ORDER_RESULT%]") then
        local stage, action, detail = AF_Match(msg, "^%[FRIEND_ORDER_RESULT%]%s+(%a+)%s+([%w_]+)%s*(.*)$")
        if guid and stage and action then
            BotCache.orderFeedback = { stage = stage, action = action, detail = detail or "" }
            RefreshMasterTab()
        end
        return true

    -- 2. [FRIEND_CONTEXT] (Zero Token Self-Context)
    elseif AF_Match(msg, "^%[FRIEND_CONTEXT%]") then
        local raw = string.gsub(string.sub(msg, 17), "^%s+", "")
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.*)$")
            if k and v then
                local kl = string.lower(k)
                if kl == "bot" then BotCache.name = v
                elseif kl == "zonename" then BotCache.zone = v
                elseif kl == "areaname" then BotCache.subzone = v
                elseif kl == "outdoors" then BotCache.outdoors = v
                elseif kl == "ininn" then BotCache.inInn = v
                elseif kl == "resting" then BotCache.resting = v
                elseif kl == "swimming" then BotCache.swimming = v
                elseif kl == "mounted" then BotCache.mounted = v
                elseif kl == "mastername" then BotCache.masterName = v
                elseif kl == "masterdist" then BotCache.masterDist = tonumber(v) or 0
                elseif kl == "masterhp" then BotCache.masterHP = tonumber(v) or 100
                elseif kl == "mastercombat" then BotCache.masterCombat = v
                elseif kl == "mastertarget" then BotCache.masterTarget = v
                elseif kl == "mastertargethp" then BotCache.masterTargetHP = tonumber(v) or 0
                elseif kl == "mastertargetenemy" then BotCache.masterTargetEnemy = v
                elseif kl == "mastercasting" then BotCache.masterCasting = v
                elseif kl == "selfcontext" then
                    -- Parse item level (supports both avg_ilvl and avg_item_level)
                    local ilvl = AF_Match(v, '"avg_ilvl":%s*(%d+)') or AF_Match(v, '"avg_item_level":%s*(%d+)')
                    if ilvl then BotCache.ilvl = tonumber(ilvl) or 0 end

                    local free = AF_Match(v, '"free_bag_slots":%s*(%d+)')
                    if free then BotCache.freeBags = tonumber(free) or 0 end
                    local tot = AF_Match(v, '"total_bag_slots":%s*(%d+)')
                    if tot then BotCache.totalBags = tonumber(tot) or 0 end
                    local wat = AF_Match(v, '"water_count":%s*(%d+)')
                    if wat then BotCache.waterCount = tonumber(wat) or 0 end
                    local fd = AF_Match(v, '"food_count":%s*(%d+)')
                    if fd then BotCache.foodCount = tonumber(fd) or 0 end
                    local pot = AF_Match(v, '"potions_count":%s*(%d+)')
                    if pot then BotCache.potionsCount = tonumber(pot) or 0 end

                    -- If explicit consumable counts were not provided, parse bag_items array
                    local bagJson = AF_Match(v, '"bag_items":%s*(%b[])')
                    if bagJson and (not wat or not fd or not pot) then
                        local countedWater = 0
                        local countedFood = 0
                        local countedPot = 0
                        for iname, icnt in string.gfind(bagJson, '"name":%s*"([^"]+)",%s*"count":%s*(%d+)') do
                            local cnt = tonumber(icnt) or 1
                            local nl = string.lower(iname)
                            if string.find(nl, "water") or string.find(nl, "drink") or string.find(nl, "milk") or string.find(nl, "juice") or string.find(nl, "tea") or string.find(nl, "ale") or string.find(nl, "wine") or string.find(nl, "brew") then
                                countedWater = countedWater + cnt
                            elseif string.find(nl, "potion") or string.find(nl, "elixir") or string.find(nl, "bandage") or string.find(nl, "flask") or string.find(nl, "remedy") then
                                countedPot = countedPot + cnt
                            else
                                countedFood = countedFood + cnt
                            end
                        end
                        if not wat then BotCache.waterCount = countedWater end
                        if not fd then BotCache.foodCount = countedFood end
                        if not pot then BotCache.potionsCount = countedPot end
                        if not tot or BotCache.totalBags == 0 then
                            BotCache.totalBags = 16
                            BotCache.freeBags = math.max(0, 16 - (countedWater + countedFood + countedPot > 0 and 4 or 0))
                        end
                    end

                    -- Extract quests (supports both complete boolean format and title string format)
                    BotCache.activeQuests = {}
                    for qid, qcomp in string.gfind(v, '{"id":%s*(%d+),%s*"complete":%s*(%a+)}') do
                        table.insert(BotCache.activeQuests, {id = qid, title = "Quest #" .. qid, complete = (qcomp == "true")})
                    end
                    if table.getn(BotCache.activeQuests) == 0 then
                        for qid, qtitle in string.gfind(v, '{"id":%s*(%d+),%s*"title":%s*"([^"]+)"}') do
                            table.insert(BotCache.activeQuests, {id = qid, title = qtitle, complete = false})
                        end
                    end

                    -- Extract crowd_count if present
                    local crowd = AF_Match(v, '"crowd_count":%s*(%d+)')
                    if crowd then
                        BotCache.crowdCount = tonumber(crowd)
                    end

                    -- Extract surroundings if nearby entities array is included in json
                    local nearbyJson = AF_Match(v, '"nearby":%s*(%b[])')
                    if nearbyJson then
                        local foundSurroundings = {}
                        for itemStr in string.gfind(nearbyJson, '(%b{})') do
                            local ntype = AF_Match(itemStr, '"type":%s*"([^"]+)"') or "ENTITY"
                            local nname = AF_Match(itemStr, '"name":%s*"([^"]+)"') or "Unknown"
                            local ndist = AF_Match(itemStr, '"dist":%s*([%d%.]+)') or "0"
                            local isFocus = AF_Match(itemStr, '"focus":%s*true')
                            local prefix = isFocus and "FOCUS_TARGET: " or (string.upper(ntype) .. ": ")
                            table.insert(foundSurroundings, prefix .. nname .. " (" .. ndist .. "y)")
                        end
                        if table.getn(foundSurroundings) > 0 then
                            BotCache.surroundings = foundSurroundings
                        end
                    end

                    -- Extract combat_spells (with SpellID and rank)
                    local spellsJson = AF_Match(v, '"combat_spells":%s*(%b[])')
                    if spellsJson then
                        local foundSpells = {}
                        for itemStr in string.gfind(spellsJson, '(%b{})') do
                            local sid = AF_Match(itemStr, '"id":%s*(%d+)')
                            local sname = AF_Match(itemStr, '"name":%s*"([^"]+)"')
                            local srank = AF_Match(itemStr, '"rank":%s*"([^"]+)"') or ""
                            if sid and sname then
                                table.insert(foundSpells, {
                                    id = tonumber(sid),
                                    name = sname,
                                    rank = srank
                                })
                            end
                        end
                        if table.getn(foundSpells) > 0 then
                            BotCache.combatSpells = foundSpells
                        end
                    end

                    -- Extract playerbot strategies (combat and non-combat)
                    local pbJson = AF_Match(v, '"playerbot":%s*(%b{})')
                    if pbJson then
                        local cbtJson = AF_Match(pbJson, '"strategies_combat":%s*(%b[])')
                        if cbtJson then
                            local cbtList = {}
                            for sname in string.gfind(cbtJson, '"([^"]+)"') do
                                table.insert(cbtList, sname)
                            end
                            BotCache.combatStrategies = cbtList
                        end
                        local ncJson = AF_Match(pbJson, '"strategies_non_combat":%s*(%b[])')
                        if ncJson then
                            local ncList = {}
                            for sname in string.gfind(ncJson, '"([^"]+)"') do
                                table.insert(ncList, sname)
                            end
                            BotCache.nonCombatStrategies = ncList
                        end
                    end
                else
                    UpdateCognitiveField(string.gsub(kl, "[%s_%-]", ""), v, false)
                end
            end
        end
        RequestRefresh(true)
        return true

    -- 3. [FRIEND_MINDSET]
    elseif AF_Match(msg, "^%[FRIEND_MINDSET%]") then
        local raw = string.gsub(string.sub(msg, 17), "^%s+", "")
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
            if k and v then
                local kl = string.lower(k)
                if kl == "bot" then BotCache.name = v
                elseif kl == "mindset" then BotCache.mindset = string.upper(v)
                elseif kl == "claimed" then BotCache.claimed = v
                elseif kl == "llm" then BotCache.bridgeEnabled = (string.upper(v) == "CONNECTED" or v == "1" or string.lower(v) == "true")
                elseif kl == "commitmentwindow" then BotCache.commitmentWindow = v
                elseif kl == "tokenssaved" then BotCache.tokensSaved = tonumber(v) or 0
                elseif kl == "coprocessed" then BotCache.coProcessed = tonumber(v) or 0
                elseif kl == "sensoryreused" then BotCache.sensoryReused = tonumber(v) or 0
                elseif kl == "thinkingcadence" then
                    BotCache.thinkingCadence = NormalizeThinkingBracket(v)
                    UpdateThinkingButton()
                elseif kl == "standingdirective" or kl == "standing_directive" then
                    BotCache.standingDirective = v
                elseif kl == "nextcommands" or kl == "next_commands" then
                    BotCache.nextCommands = v
                end
            end
        end
        RefreshMasterTab()
        return true

    -- 3b. [FRIEND_DIAG] (RAM-first transport, cache freshness, context size)
    elseif AF_Match(msg, "^%[FRIEND_DIAG%]") then
        local raw = string.gsub(string.sub(msg, 14), "^%s+", "")
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
            if k and v then
                local kl = string.lower(k)
                if kl == "bot" then BotCache.name = v
                elseif kl == "transport" then BotCache.transport = v
                elseif kl == "session" then BotCache.transportSession = v
                elseif kl == "framessent" then BotCache.transportFrames = tonumber(v) or 0
                elseif kl == "refreshes" then BotCache.transportRefreshes = tonumber(v) or 0
                elseif kl == "cacheage" then BotCache.cacheAge = tonumber(v) or 0
                elseif kl == "contexttokens" then BotCache.contextTokens = tonumber(v) or 0
                elseif kl == "contextceiling" then BotCache.contextCeiling = tonumber(v) or 0
                elseif kl == "rambytes" then BotCache.ramBytes = tonumber(v) or 0
                elseif kl == "ramcachedbots" then BotCache.ramCachedBots = tonumber(v) or 0
                elseif kl == "summaryage" then BotCache.summaryAge = tonumber(v) or 0
                elseif kl == "rolloutstage" then BotCache.rolloutStage = tonumber(v) or 0
                elseif kl == "sqlcompat" then BotCache.sqlCompat = v
                elseif kl == "diagnostic" then BotCache.diagNote = v
                elseif kl == "preflight" or kl == "preflightstatus" then BotCache.preflightStatus = string.upper(v)
                elseif kl == "preflightwarnings" or kl == "warnings" then BotCache.preflightWarnings = tonumber(v)
                elseif kl == "preflightfailures" or kl == "failures" then BotCache.preflightFailures = tonumber(v)
                elseif kl == "preflightdetail" then BotCache.preflightDetail = v
                end
            end
        end
        RefreshMasterTab()
        return true

    -- 3b2. [FRIEND_PREFLIGHT] (Read-only preflight health summary if published)
    elseif AF_Match(msg, "^%[FRIEND_PREFLIGHT%]") then
        local raw = string.gsub(string.sub(msg, 19), "^%s+", "")
        local decoded = AF_Match(raw, "^%s*{") and AFDecodeObject and AFDecodeObject(raw) or nil
        if decoded then
            if decoded.status then BotCache.preflightStatus = string.upper(tostring(decoded.status)) end
            if decoded.warnings ~= nil then BotCache.preflightWarnings = tonumber(decoded.warnings) end
            if decoded.failures ~= nil then BotCache.preflightFailures = tonumber(decoded.failures) end
            if decoded.detail then BotCache.preflightDetail = tostring(decoded.detail) end
        else
            for _, line in ipairs(UnflattenLines(raw)) do
                local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
                if k and v then
                    local kl = string.lower(k)
                    if kl == "status" then BotCache.preflightStatus = string.upper(v)
                    elseif kl == "warnings" then BotCache.preflightWarnings = tonumber(v)
                    elseif kl == "failures" then BotCache.preflightFailures = tonumber(v)
                    elseif kl == "detail" then BotCache.preflightDetail = v
                    end
                end
            end
        end
        RefreshMasterTab()
        return true

    -- 3c. [FRIEND_API] (server-owned Bot API v1 overview/catalogue/contract)
    elseif AF_Match(msg, "^%[FRIEND_API%]") then
        local raw = string.gsub(string.sub(msg, 13), "^%s+", "")
        local fields = {}
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
            if k and v then fields[string.lower(k)] = v end
        end

        local view = string.lower(fields.view or "overview")
        if fields.bot then BotCache.name = fields.bot end
        if fields.apiversion then BotCache.apiVersion = tonumber(fields.apiversion) or BotCache.apiVersion end
        if fields.capabilityrevision then BotCache.capabilityRevision = tonumber(fields.capabilityrevision) or BotCache.capabilityRevision end
        if fields.execution then BotCache.apiExecution = string.upper(fields.execution) end
        if fields.ownertier then BotCache.apiOwnerTier = string.upper(fields.ownertier) end
        if fields.rawpassthrough then BotCache.apiRawPassthrough = string.upper(fields.rawpassthrough) end
        if fields.nativediscovery then BotCache.apiNativeDiscovery = string.upper(fields.nativediscovery) end
        if fields.curated then BotCache.apiCuratedCount = tonumber(fields.curated) or 0 end
        if fields.autonomous then BotCache.apiAutonomousCount = tonumber(fields.autonomous) or 0 end
        if fields.ownercommand then BotCache.apiOwnerCount = tonumber(fields.ownercommand) or 0 end
        if fields.gmmanual then BotCache.apiGmCount = tonumber(fields.gmmanual) or 0 end

        if view == "catalog" then
            BotCache.apiCatalog = {}
            BotCache.apiCatalogLoaded = true
            BotCache.apiCatalogFilter = fields.filter or "all"
            BotCache.apiCatalogTruncated = string.upper(fields.truncated or "NO") == "YES"
            for item in string.gfind(tostring(fields.catalog or ""), "[^;]+") do
                local name, category, authority = AF_Match(item, "^([^~]+)~([^~]+)~([^~]+)$")
                if name then
                    table.insert(BotCache.apiCatalog, {
                        name = name,
                        category = category or "other",
                        authority = authority or "unknown"
                    })
                end
            end
            table.sort(BotCache.apiCatalog, function(a, b)
                if a.category == b.category then return a.name < b.name end
                return a.category < b.category
            end)
            BotCache.apiError = ""
        elseif view == "contract" then
            BotCache.apiContract = {
                apiVersion = tonumber(fields.apiversion) or BotCache.apiVersion,
                capabilityRevision = tonumber(fields.capabilityrevision) or BotCache.capabilityRevision,
                name = fields.name or "",
                category = fields.category or "",
                description = fields.description or "",
                authority = fields.authority or "unknown",
                bindingKind = fields.bindingkind or "unknown",
                nativeBinding = fields.nativebinding or "none",
                completion = fields.completion or "unknown",
                preconditions = fields.preconditions or "none",
                parameters = fields.parameters or "none",
                parameterSchema = fields.parameterschema or "",
                resultSchema = fields.resultschema or ""
            }
            BotCache.apiError = ""
            if AzerothFriendApiCapabilityEdit and fields.name then
                AzerothFriendApiCapabilityEdit:SetText(fields.name)
            end
        elseif view == "error" then
            BotCache.apiError = fields.error or "Bot API request failed."
        end

        RefreshMasterTab()
        return true

    -- 3d. [FRIEND_GOAL] (Dynamic AI Goal & Tactical Action Suggestions)
    elseif AF_Match(msg, "^%[FRIEND_GOAL%]") then
        local raw = AF_Match(msg, "^%[FRIEND_GOAL%]%s*(.*)$")
        local decoded = AFDecodeObject and AFDecodeObject(raw)
        local hasActions = false
        if decoded and type(decoded) == "table" then
            if decoded.bot then BotCache.name = decoded.bot end
            if decoded.memory_summary ~= nil then
                BotCache.memorySummary = decoded.memory_summary or ""
            end
            if decoded.suggested_actions ~= nil then
                BotCache.suggestedActions = decoded.suggested_actions
                if decoded.suggested_actions ~= "" then
                    hasActions = true
                end
            end
            if decoded.action_summary ~= nil then
                BotCache.actionSummary = decoded.action_summary
            end
            if decoded.status then BotCache.goalStatus = decoded.status end
            if decoded.enabled ~= nil then BotCache.autonomyEnabled = decoded.enabled end
            if decoded.standing_directive ~= nil then BotCache.standingDirective = decoded.standing_directive or "" end
        else
            for _, line in ipairs(UnflattenLines(raw)) do
                local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
                if k and v then
                    local kl = string.lower(k)
                    if kl == "memory_summary" then BotCache.memorySummary = v
                    elseif kl == "suggested_actions" or kl == "action" or kl == "actions" then
                        BotCache.suggestedActions = v
                        hasActions = true
                    elseif kl == "action_summary" or kl == "summary" then BotCache.actionSummary = v
                    elseif kl == "status" then BotCache.goalStatus = v
                    elseif kl == "bot" then BotCache.name = v
                    end
                end
            end
        end

        local actionEdit = getglobal("AzerothFriendActionEdit")
        if actionEdit and not AF_HasFocus(actionEdit) and decoded and decoded.suggested_actions ~= nil then
            actionEdit:SetText(BotCache.suggestedActions or "")
        end

        if AFProcessExtension then
            pcall(AFProcessExtension, msg)
        end

        if hasActions then
            AFThinking["actions"] = 0
            AFThinking["both"] = 0
        end
        if not hasActions or (decoded and (decoded.goal or decoded.long_goal)) then
            AFThinking["short"] = 0
            AFThinking["long"] = 0
            if not AFThinking["actions"] or AFThinking["actions"] == 0 then
                AFThinking["both"] = 0
            end
        end
        RefreshMasterTab()
        return true

    -- 4. [FRIEND_THOUGHT]
    elseif AF_Match(msg, "^%[FRIEND_THOUGHT%]") then
        local raw = string.gsub(string.sub(msg, 17), "^%s+", "")
        local newThought = nil
        local thoughtPlanId, queuedActions, nextCommands
        local newMindset = nil
        local newSource = nil
        local sawKnownField = false
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.*)$")
            if k and v then
                local kl = string.gsub(string.lower(k), "[%s_%-]", "")
                if UpdateCognitiveField(kl, v, true) then
                    if kl == "thought" then
                        newThought = v
                    elseif kl == "planid" then
                        thoughtPlanId = v ~= "" and v or nil
                        BotCache.lastThoughtPlanId = v
                    elseif kl == "actions" or kl == "queuedactions" then
                        queuedActions = v
                    elseif kl == "nextcommands" then
                        nextCommands = v
                    end
                    sawKnownField = true
                elseif string.find(kl, "speech") then
                    BotCache.speech = v
                    sawKnownField = true
                elseif string.find(kl, "heard") then
                    local chan, who, txt = AF_Match(v, "^%[([^%]]+)%]%s*([^:]+):%s*(.+)$")
                    if chan and who and txt then
                        RecordChat(who, string.lower(chan), txt)
                    else
                        RecordChat("Overheard", "say", v)
                    end
                    sawKnownField = true
                elseif string.find(kl, "source") or string.find(kl, "src") then
                    newSource = v
                    sawKnownField = true
                elseif string.find(kl, "mindset") then
                    BotCache.mindset = v
                    newMindset = v
                    sawKnownField = true
                end
            end
        end

        -- Deterministic replies are sometimes plain prose without field keys. They
        -- used to be dropped, which left the panel frozen on an old plan thought.
        if not sawKnownField then
            local prose = string.gsub(string.gsub(string.gsub(raw, "^Bot:%s*[^|]*|", ""), "^%s+", ""), "%s+$", "")
            if prose ~= "" then
                BotCache.thought = prose
                newThought = prose
            end
        end

        if not newSource and newThought then
            if string.find(newThought, "Tactical routine") or string.find(newThought, "ai_tactics") then
                newSource = "ai_tactics"
            elseif string.find(newThought, "Executing ordered tactical action") or string.find(newThought, "owner_action") then
                newSource = "owner_action"
            end
        end

        -- Record into real-time thought timeline with grouping & encounter awareness
        if newThought and newThought ~= "" and newThought ~= "None" then
            local curMindset = string.upper(newMindset or BotCache.mindset or "IDLE")
            local nowTime = date("%H:%M:%S")
            local lastH = BotCache.thoughtHistory[table.getn(BotCache.thoughtHistory)]
            -- [MAF-048] Clean and normalize thought text for deduplication comparison
            local cleanNew = string.lower(string.gsub(string.gsub(newThought, "^%s+", ""), "[%s%.]+$", ""))
            local cleanLast = lastH and string.lower(string.gsub(string.gsub(tostring(lastH.thought or ""), "^%s+", ""), "[%s%.]+$", "")) or ""

            if lastH and lastH.plan_id == thoughtPlanId and (lastH.thought == newThought or cleanNew == cleanLast) then
                -- Same thought repeated: increment repeat counter and update last observed timestamp
                lastH.count = (lastH.count or 1) + 1
                lastH.lastTime = nowTime
                if newSource then lastH.source = newSource end
                if nextCommands and nextCommands ~= "" then lastH.next_commands = nextCommands end
            elseif not thoughtPlanId and curMindset == "COMBAT" and lastH and not lastH.plan_id and lastH.mindset == "COMBAT" and lastH.isEncounter and (BotCache.target and BotCache.target ~= "None" and lastH.target == BotCache.target) then
                -- Same combat encounter target: group into encounter sequence
                lastH.count = (lastH.count or 1) + 1
                lastH.lastTime = nowTime
                if newSource then lastH.source = newSource end
                if not lastH.actions then lastH.actions = {} end
                if table.getn(lastH.actions) < 5 then
                    table.insert(lastH.actions, { time = nowTime, text = newThought, source = newSource })
                else
                    lastH.actions[table.getn(lastH.actions)] = { time = nowTime, text = newThought, source = newSource }
                end
                lastH.thought = newThought
            else
                -- New timeline item
                local isCombat = (curMindset == "COMBAT")
                local entry = {
                    time = nowTime,
                    lastTime = nowTime,
                    mindset = curMindset,
                    thought = newThought,
                    plan_id = thoughtPlanId,
                    queued_actions = queuedActions,
                    next_commands = nextCommands,
                    source = newSource,
                    count = 1,
                    isEncounter = isCombat,
                    target = isCombat and (BotCache.target or "Enemy") or nil,
                    actions = isCombat and { { time = nowTime, text = newThought, source = newSource } } or nil
                }
                table.insert(BotCache.thoughtHistory, entry)
                if table.getn(BotCache.thoughtHistory) > 8 then
                    table.remove(BotCache.thoughtHistory, 1)
                end
            end
        end

        RequestRefresh(true)
        return true

    -- 5. [FRIEND_ACTIONS]
    elseif AF_Match(msg, "^%[FRIEND_ACTIONS%]") then
        local raw = string.gsub(string.sub(msg, 17), "^%s+", "")
        BotCache.actionResult = ""
        BotCache.actionError = ""
        local evKind, evAction, evPlanId, evStepIdx, evRev, evOutcome, evDetail
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
            if k and v then
                local kl = string.lower(k)
                if kl == "active" or kl == "command" or kl == "capability" then
                    BotCache.activeAction = v
                    evAction = v
                elseif kl == "status" then BotCache.actionStatus = v
                elseif kl == "step" then BotCache.actionStep = v
                elseif kl == "movement" then BotCache.movementTarget = v
                elseif kl == "next" then BotCache.nextAction = v
                elseif kl == "params" then BotCache.actionParams = v
                elseif kl == "result" then
                    BotCache.actionResult = v
                    evDetail = v
                elseif kl == "error" then
                    BotCache.actionError = v
                    BotCache.lastActionError = v
                    BotCache.lastActionErrorTime = date("%H:%M:%S")
                    evDetail = v
                elseif kl == "apiversion" then BotCache.apiVersion = tonumber(v) or BotCache.apiVersion
                elseif kl == "authority" then BotCache.actionAuthority = v
                elseif kl == "bindingkind" then BotCache.actionBinding = v
                elseif kl == "nativebinding" then BotCache.actionNativeBinding = v
                elseif kl == "completion" then BotCache.actionCompletion = v
                elseif kl == "verified" then BotCache.actionVerified = string.lower(v)
                elseif kl == "outcome_code" or kl == "outcomecode" then
                    BotCache.outcomeCode = v
                    evOutcome = v
                elseif kl == "plan_id" or kl == "planid" then
                    BotCache.planId = v
                    evPlanId = v
                elseif kl == "step_index" or kl == "stepindex" then
                    evStepIdx = tonumber(v)
                elseif kl == "control_revision" or kl == "controlrevision" then
                    evRev = tonumber(v)
                elseif kl == "kind" or kl == "event" then
                    evKind = v
                elseif kl == "detail" then
                    evDetail = v
                end
            end
        end
        if evKind == "plan_step_started" or evKind == "plan_step_completed" or
           evKind == "plan_step_failed" or evKind == "plan_interrupted" then
            RecordPlanEvent({
                kind = evKind,
                outcome_code = evOutcome or BotCache.outcomeCode,
                action_type = evAction or BotCache.activeAction,
                plan_id = evPlanId,
                step_index = evStepIdx,
                control_revision = evRev,
                detail = evDetail,
            })
        end
        RefreshMasterTab()
        return true

    -- 6. [FRIEND_ENV]
    elseif AF_Match(msg, "^%[FRIEND_ENV%]") then
        local raw = string.gsub(string.sub(msg, 13), "^%s+", "")
        BotCache.surroundings = UnflattenLines(raw)
        RefreshMasterTab()
        return true

    -- 7. [FRIEND_MEMORY]
    elseif AF_Match(msg, "^%[FRIEND_MEMORY%]") then
        local raw = string.gsub(string.sub(msg, 16), "^%s+", "")
        local decoded = AFDecodeObject and AFDecodeObject(raw)
        if decoded and type(decoded) == "table" then
            if decoded.memory_summary ~= nil then
                BotCache.memorySummary = decoded.memory_summary or ""
            end
            if type(decoded.memories) == "table" then
                BotCache.memories = decoded.memories
            elseif type(decoded.memories) == "string" then
                BotCache.memories = UnflattenLines(decoded.memories)
            end
        else
            local mems = {}
            for _, line in ipairs(UnflattenLines(raw)) do
                local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
                if k and string.lower(k) == "memory_summary" then
                    BotCache.memorySummary = v
                else
                    table.insert(mems, line)
                end
            end
            BotCache.memories = mems
        end
        local gs = AFGetGoalState and AFGetGoalState() or nil
        if gs and BotCache.memorySummary ~= "" then
            gs.memory_summary = BotCache.memorySummary
        end
        RefreshMasterTab()
        return true

    -- 8. [FRIEND_CONFIG] (Server bot configuration sync)
    elseif AF_Match(msg, "^%[FRIEND_CONFIG%]") then
        local raw = AF_Match(msg, "^%[[^%]]+%]%s*(.*)$")
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
            if k and v then
                local kl = string.lower(k)
                if kl == "bot" or kl == "name" or kl == "controlledbot" or kl == "primarybot" then
                    BotCache.name = v
                end
            end
        end
        RefreshMasterTab()
        return true

    -- 9. [FRIEND_ERROR] (Direct Action & Assist Diagnostics from Server)
    elseif AF_Match(msg, "^%[FRIEND_ERROR%]") then
        local raw = AF_Match(msg, "^%[[^%]]+%]%s*(.*)$")
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
            if k and v then
                local kl = string.lower(k)
                if kl == "error" or kl == "err" or kl == "msg" then
                    BotCache.lastActionError = v
                    BotCache.lastActionErrorTime = date("%H:%M:%S")
                    BotCache.errorCount = (BotCache.errorCount or 0) + 1
                    if not BotCache.errorHistory then BotCache.errorHistory = {} end
                    table.insert(BotCache.errorHistory, { time = BotCache.lastActionErrorTime, error = v, bot = BotCache.name })
                    if table.getn(BotCache.errorHistory) > 10 then table.remove(BotCache.errorHistory, 1) end
                elseif kl == "bot" and v ~= "" then
                    BotCache.name = v
                end
            end
        end
        RefreshMasterTab()
        return true

    -- 10. [FRIEND_EVENT] (Structured Plan Step Lifecycle Events: started/completed/failed/interrupted)
    elseif AF_Match(msg, "^%[FRIEND_EVENT%]") then
        local raw = string.gsub(string.sub(msg, 15), "^%s+", "")
        local decoded = AF_Match(raw, "^%s*{") and AFDecodeObject and AFDecodeObject(raw) or nil
        if decoded then
            if decoded.bot and decoded.bot ~= "" then BotCache.name = tostring(decoded.bot) end
            RecordPlanEvent({
                seq = decoded.seq,
                kind = decoded.kind or decoded.event,
                outcome_code = decoded.outcome_code or decoded.outcomeCode,
                action_type = decoded.action_type or decoded.action,
                plan_id = decoded.plan_id or decoded.planId,
                step_index = decoded.step_index or decoded.stepIndex,
                control_revision = decoded.control_revision or decoded.controlRevision,
                detail = decoded.detail or decoded.message,
            })
        else
            local ev = {}
            for _, line in ipairs(UnflattenLines(raw)) do
                local k, v = AF_Match(line, "^([^:]+):%s*(.+)$")
                if k and v then
                    local kl = string.lower(k)
                    if kl == "bot" and v ~= "" then BotCache.name = v
                    elseif kl == "seq" then ev.seq = tonumber(v)
                    elseif kl == "kind" or kl == "event" then ev.kind = v
                    elseif kl == "outcome_code" or kl == "outcomecode" then ev.outcome_code = v
                    elseif kl == "action_type" or kl == "action" then ev.action_type = v
                    elseif kl == "plan_id" or kl == "planid" then ev.plan_id = v
                    elseif kl == "step_index" or kl == "stepindex" then ev.step_index = tonumber(v)
                    elseif kl == "control_revision" or kl == "controlrevision" then ev.control_revision = tonumber(v)
                    elseif kl == "detail" or kl == "message" then ev.detail = v
                    end
                end
            end
            RecordPlanEvent(ev)
        end
        RefreshMasterTab()
        return true

    -- 11. [FRIEND_BRAIN] (Fast Brain, Ownership & Failure Holds telemetry)
    elseif AF_Match(msg, "^%[FRIEND_BRAIN%]") then
        local raw = AF_Match(msg, "^%[FRIEND_BRAIN%]%s*(.*)$") or ""
        for _, line in ipairs(UnflattenLines(raw)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.*)$")
            if k and v ~= nil then
                local kl = string.lower(Trim(k))
                local vt = Trim(v)
                if kl == "bot" and vt ~= "" then
                    BotCache.name = vt
                elseif kl == "owner" then
                    BotCache.brainOwner = (vt ~= "" and vt) or "None"
                elseif kl == "ownerreason" or kl == "owner_reason" then
                    BotCache.brainOwnerReason = vt
                elseif kl == "ticks" then
                    BotCache.brainTicks = tonumber(vt) or 0
                elseif kl == "actions" then
                    BotCache.brainActions = tonumber(vt) or 0
                elseif kl == "nomove" or kl == "no_move" then
                    local vl = string.lower(vt)
                    BotCache.brainNoMove = (vl == "true" or vl == "1" or vl == "yes")
                elseif kl == "lastband" or kl == "last_band" then
                    BotCache.brainLastBand = (vt ~= "" and vt) or "Idle(0)"
                elseif kl == "lastaction" or kl == "last_action" then
                    BotCache.brainLastAction = (vt ~= "" and vt) or "none"
                elseif kl == "lastoutcome" or kl == "last_outcome" then
                    BotCache.brainLastOutcome = (vt ~= "" and vt) or "idle"
                elseif kl == "lastreason" or kl == "last_reason" then
                    BotCache.brainLastReason = vt
                elseif kl == "holds" then
                    BotCache.brainHolds = (vt ~= "" and vt) or "none"
                end
            end
        end
        RefreshMasterTab()
        return true

    -- 12. [FRIEND_STRATS] (Live Strategies & Consensus telemetry)
    elseif AF_Match(msg, "^%[FRIEND_STRATS%]") then
        local raw = AF_Match(msg, "^%[FRIEND_STRATS%]%s*(.*)$") or ""
        local norm = string.gsub(raw, "[\r\n]+", "|")
        for _, line in ipairs(UnflattenLines(norm)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.*)$")
            if k and v ~= nil then
                local kl = string.gsub(string.lower(Trim(k)), "[%s_%-]", "")
                local vt = Trim(v)
                if kl == "bot" and vt ~= "" then
                    BotCache.name = vt
                elseif kl == "combat" or kl == "co" then
                    BotCache.stratsCombat = vt
                elseif kl == "noncombat" or kl == "nc" then
                    BotCache.stratsNonCombat = vt
                elseif kl == "react" or kl == "reaction" then
                    BotCache.stratsReact = vt
                end
            end
        end
        RefreshMasterTab()
        return true

    -- 13. [FRIEND_TRACE] (Prompt & Response Trace telemetry)
    elseif AF_Match(msg, "^%[FRIEND_TRACE%]") then
        local raw = AF_Match(msg, "^%[FRIEND_TRACE%]%s*(.*)$") or ""
        local norm = string.gsub(raw, "[\r\n]+", "|")
        for _, line in ipairs(UnflattenLines(norm)) do
            local k, v = AF_Match(line, "^([^:]+):%s*(.*)$")
            if k and v ~= nil then
                local kl = string.gsub(string.lower(Trim(k)), "[%s_%-]", "")
                local vt = Trim(v)
                if kl == "bot" and vt ~= "" then
                    BotCache.name = vt
                elseif kl == "bracket" then
                    BotCache.traceBracket = vt
                elseif kl == "tokens" then
                    BotCache.traceTokens = tonumber(vt) or 0
                elseif kl == "steps" then
                    BotCache.traceSteps = vt
                elseif kl == "rejected" then
                    BotCache.traceRejected = vt
                elseif kl == "response" then
                    BotCache.traceResponse = vt
                end
            end
        end
        RefreshMasterTab()
        return true

    -- 14. [FRIEND_GEAR] (Gear upgrade hints + Inspector forwarding)
    elseif AF_Match(msg, "^%[FRIEND_GEAR%]") then
        local raw = AF_Match(msg, "^%[FRIEND_GEAR%]%s*(.*)$") or ""
        local upgradeHints = {}
        local inlineUpgrades = nil
        local sawHeader = false
        local sawUpgradesKey = false
        for line in string.gfind(raw, "([^\r\n]+)") do
            local trimmedLine = Trim(line)
            if AF_Match(trimmedLine, "^UPGRADE|") then
                for _, seg in ipairs(UnflattenLines(trimmedLine)) do
                    local summary = AF_Match(seg, "^summary=(.+)$")
                    if summary then
                        local cleanSummary = Trim(summary)
                        if cleanSummary ~= "" then
                            table.insert(upgradeHints, cleanSummary)
                        end
                    end
                end
            else
                for _, seg in ipairs(UnflattenLines(trimmedLine)) do
                    if AF_Match(seg, "^HEADER$") then
                        sawHeader = true
                    else
                        local botEq = AF_Match(seg, "^bot=(.+)$")
                        if botEq and Trim(botEq) ~= "" and (not BotCache.name or BotCache.name == "") then
                            BotCache.name = Trim(botEq)
                        else
                            local k, v = AF_Match(seg, "^([^:]+):%s*(.*)$")
                            if k and v ~= nil then
                                local kl = string.gsub(string.lower(Trim(k)), "[%s_%-]", "")
                                local vt = Trim(v)
                                if kl == "bot" and vt ~= "" then
                                    BotCache.name = vt
                                elseif kl == "upgrades" or kl == "upgrade" then
                                    sawUpgradesKey = true
                                    if vt ~= "" then
                                        inlineUpgrades = vt
                                    end
                                end
                            end
                        end
                    end
                end
            end
        end
        if table.getn(upgradeHints) > 0 then
            BotCache.gearUpgrades = table.concat(upgradeHints, "; ")
        elseif inlineUpgrades ~= nil then
            BotCache.gearUpgrades = inlineUpgrades
        elseif sawUpgradesKey or sawHeader then
            BotCache.gearUpgrades = ""
        end
        if AFProcessExtension then
            pcall(AFProcessExtension, msg)
        end
        RefreshMasterTab()
        return true
    end

    return false
end

-- ----------------------------------------------------------------------------
-- Bulletproof Chat Error Interceptor & AddMessage Hook
-- ----------------------------------------------------------------------------

HandleInterceptedActionError = function(rawText)
    if not rawText or type(rawText) ~= "string" then return false end
    local lower = string.lower(rawText)
    if (string.find(lower, "assist") and string.find(lower, "failed")) or
       string.find(lower, ": failed") or string.find(lower, "dps assist") or string.find(lower, "tank assist") or
       string.find(lower, ": impossible") or string.find(lower, ": useless") or string.find(lower, ": unknown action") or
       string.find(lower, ": not enough mana") or string.find(lower, ": out of range") or string.find(lower, ": cannot cast") or
       string.find(lower, ": spell not learned") or string.find(lower, "unknown companion command") or
       string.find(lower, "companion unavailable or not owned") or string.find(lower, "invalid action") then
        local clean = string.gsub(string.gsub(rawText, "|c%x%x%x%x%x%x%x%x", ""), "|r", "")
        clean = string.gsub(string.gsub(clean, "^%s+", ""), "%s+$", "")
        BotCache.lastActionError = clean
        BotCache.lastActionErrorTime = date("%H:%M:%S")
        BotCache.errorCount = (BotCache.errorCount or 0) + 1
        if not BotCache.errorHistory then BotCache.errorHistory = {} end
        table.insert(BotCache.errorHistory, { time = BotCache.lastActionErrorTime, error = clean, bot = BotCache.name })
        if table.getn(BotCache.errorHistory) > 10 then table.remove(BotCache.errorHistory, 1) end
        RefreshMasterTab()
        return true -- Suppress!
    end
    return false
end

-- Hook AddMessage on all active chat frames to guarantee suppression
local function HookChatFrame(frame)
    if not frame or not frame.AddMessage or frame._afHooked then return end
    frame._afHooked = true
    local orig = frame.AddMessage
    frame.AddMessage = function(self, text, r, g, b, id, a1, a2, a3, a4)
        if HandleInterceptedActionError(text) then
            return
        end
        if GetSettings().filterChat and IsAzerothFriendSystemLine(text) then
            return
        end
        return orig(self, text, r, g, b, id, a1, a2, a3, a4)
    end
end

local function HookAllChatFrames()
    for i = 1, NUM_CHAT_WINDOWS or 7 do
        local cf = getglobal("ChatFrame" .. i)
        if cf then HookChatFrame(cf) end
    end
end

local function AF_ShouldFilterChat(event, msg, sender)
    if not msg then return false end

    -- 1. Intercept and suppress playerbot action errors and companion diagnostics from ANY chat event
    if HandleInterceptedActionError(msg) then
        return true -- Completely suppress from game chat frame
    end

    -- 2. Anti-Spam: Throttle repeated bot emotes in chat (max 1 per 15s per sender in chat)
    if event == "CHAT_MSG_EMOTE" or event == "CHAT_MSG_TEXT_EMOTE" or event == "CHAT_MSG_MONSTER_EMOTE" then
        local now = GetTime()
        local senderKey = tostring(sender or "Unknown")
        if not BotCache.lastEmoteTimes then BotCache.lastEmoteTimes = {} end
        local lastTime = BotCache.lastEmoteTimes[senderKey] or 0
        if (now - lastTime) < 15 then
            return true -- Suppress rapid emote spam from chat
        end
        BotCache.lastEmoteTimes[senderKey] = now
    end

    if event ~= "CHAT_MSG_SYSTEM" then
        return false
    end

    -- The server keeps its text-mode `.af catalog` output for console and
    -- non-addon users. When this HUD requested that same data, hide only the
    -- matching catalogue lines; the structured FRIEND_API copy is rendered in
    -- the Bot API tab instead.
    if GetTime() <= (BotCache.catalogSilenceUntil or 0) then
        local clean = string.gsub(string.gsub(msg, "|c%x%x%x%x%x%x%x%x", ""), "|r", "")
        if string.find(clean, "^=== AzerothFriend Action Catalogue") or
           string.find(clean, "^[%w_%-]+%(") or string.find(clean, "^[%w_%-]+ v%d") or
           string.find(clean, "^Authority:") or string.find(clean, "^Preconditions:") or
           string.find(clean, "^Parameters:") or string.find(clean, "^Result:") or
           string.find(clean, "^Tip: %.af catalog") or string.find(clean, "^Tip: %.af run") or
           string.find(clean, "^%.%.%. %(") or string.find(clean, "^Unknown capability '") then
            return true
        end
    end

    if GetSettings().filterChat and IsAzerothFriendSystemLine(msg) then
        return true
    end

    if not (AF_Match(msg, "^%[AF1%] ") or AF_Match(msg, "^%[FRIEND_%u+%] ") or AF_Match(msg, "^Azeroth Friend Monitor: ROSTER|")) then
        return false
    end

    -- The addon event listener owns telemetry processing, once per event.
    return GetSettings().filterChat
end

-- ----------------------------------------------------------------------------
-- UI Setup & Wire-up
-- ----------------------------------------------------------------------------

local function MakeDraggable(frame, titleBar)
    if not frame or not titleBar then return end
    titleBar:EnableMouse(true)
    titleBar:SetScript("OnMouseDown", function()
        local self = this
        local btn = arg1
        if btn == "LeftButton" and not GetSettings().locked then
            frame:StartMoving()
        end
    end)
    titleBar:SetScript("OnMouseUp", function()
        local self = this
        local btn = arg1
        frame:StopMovingOrSizing()
        SaveFramePosition(frame)
    end)
end

local function MakeResizable(frame, minW, minH)
    if not frame then return end
    frame:SetResizable(true)
    if minW and minH and frame.SetMinResize then
        frame:SetMinResize(minW, minH)
    end
    if frame.SetClampedToScreen then frame:SetClampedToScreen(true) end

    local grip = CreateFrame("Button", nil, frame)
    AF_SetSize(grip, 16, 16)
    grip:SetPoint("BOTTOMRIGHT", -2, 2)
    grip:EnableMouse(true)

    grip:SetFrameLevel(frame:GetFrameLevel() + 10)
    grip:SetNormalTexture("Interface\\ChatFrame\\UI-ChatIM-SizeGrabber-Up")
    grip:SetHighlightTexture("Interface\\ChatFrame\\UI-ChatIM-SizeGrabber-Highlight")
    grip:SetPushedTexture("Interface\\ChatFrame\\UI-ChatIM-SizeGrabber-Down")

    grip:SetScript("OnMouseDown", function()
        local self = this
        local btn = arg1
        if btn == "LeftButton" and not GetSettings().locked then
            frame:StartSizing("BOTTOMRIGHT")
        end
    end)
    grip:SetScript("OnMouseUp", function()
        local self = this
        local btn = arg1
        frame:StopMovingOrSizing()
        SaveFramePosition(frame)
    end)
end

local function SetupFrame(frame, titleBar, minW, minH)
    if not frame then return end
    frame:SetMovable(true)
    if frame.SetClampedToScreen then frame:SetClampedToScreen(true) end
    ApplySlateWindowStyle(frame, titleBar)
    RestoreFramePosition(frame)
    MakeDraggable(frame, titleBar)
    MakeResizable(frame, minW, minH)
end

local function ApplyLayoutMode()
    local s = GetSettings()
    if s.layoutMode == "floating" then
        if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Hide() end
        if AzerothFriendStateFrame then AzerothFriendStateFrame:Show() end
        if AzerothFriendThoughtFrame then AzerothFriendThoughtFrame:Show() end
        if AzerothFriendActionFrame then AzerothFriendActionFrame:Show() end
        if AzerothFriendEnvFrame then AzerothFriendEnvFrame:Show() end
        if AzerothFriendMemoryFrame then AzerothFriendMemoryFrame:Show() end
    else
        if AzerothFriendStateFrame then AzerothFriendStateFrame:Hide() end
        if AzerothFriendThoughtFrame then AzerothFriendThoughtFrame:Hide() end
        if AzerothFriendActionFrame then AzerothFriendActionFrame:Hide() end
        if AzerothFriendEnvFrame then AzerothFriendEnvFrame:Hide() end
        if AzerothFriendMemoryFrame then AzerothFriendMemoryFrame:Hide() end
        if AzerothFriendMasterFrame then
            AzerothFriendMasterFrame:Show()
        end
    end
    RefreshMasterTab()
end

-- Minimap Button Creation & Dragging (styled after original autopilot addon)
local function SetupMinimapButton()
    if not Minimap or AzerothFriendMinimapButton then return end
    local btn = CreateFrame("Button", "AzerothFriendMinimapButton", Minimap)
    AF_SetSize(btn, 31, 31)
    btn:SetFrameStrata("MEDIUM")
    btn:SetFrameLevel(8)
    btn:SetHighlightTexture("Interface\\Minimap\\UI-Minimap-ZoomButton-Highlight")
    btn:RegisterForClicks("LeftButtonUp", "RightButtonUp")
    btn:RegisterForDrag("LeftButton")
    btn:EnableMouse(true)
    btn:SetMovable(true)

    -- Spyglass Icon with trimmed borders matching original autopilot
    local icon = btn:CreateTexture(nil, "BACKGROUND")
    AF_SetSize(icon, 20, 20)
    icon:SetPoint("TOPLEFT", btn, "TOPLEFT", 7, -5)
    icon:SetTexture("Interface\\Icons\\INV_Misc_Spyglass_03")
    icon:SetTexCoord(0.08, 0.92, 0.08, 0.92)
    btn.icon = icon

    -- Circular Tracking Border
    local border = btn:CreateTexture(nil, "OVERLAY")
    AF_SetSize(border, 53, 53)
    border:SetPoint("TOPLEFT", btn, "TOPLEFT", 0, 0)
    border:SetTexture("Interface\\Minimap\\MiniMap-TrackingBorder")

    local function UpdateMinimapPos()
        local s = GetSettings()
        local angle = math.rad(s.minimapPos or 200)
        btn:ClearAllPoints()
        btn:SetPoint("CENTER", Minimap, "CENTER", math.cos(angle) * 80, math.sin(angle) * 80)
    end
    btn.UpdateMinimapPos = UpdateMinimapPos

    btn:SetScript("OnDragStart", function()
        local self = this
        self.isDragging = true
        self:SetScript("OnUpdate", function()
            local self = this
            local mx, my = Minimap:GetCenter()
            local cx, cy = GetCursorPosition()
            local scale = Minimap:GetEffectiveScale()
            local angle = math.deg(math.atan2(cy / scale - my, cx / scale - mx))
            if angle < 0 then angle = angle + 360 end
            GetSettings().minimapPos = angle
            UpdateMinimapPos()
        end)
    end)
    btn:SetScript("OnDragStop", function()
        local self = this
        self.isDragging = false
        self:SetScript("OnUpdate", nil)
    end)

    btn:SetScript("OnClick", function()
        local self = this
        local button = arg1
        if button == "RightButton" then
            -- Toggle layout mode
            local s = GetSettings()
            s.layoutMode = (s.layoutMode == "tabbed") and "floating" or "tabbed"
            print(COLORS.HEADER .. "AzerothFriend UI: " .. COLORS.RESET .. "Layout mode set to " .. COLORS.WARNING .. s.layoutMode .. COLORS.RESET)
            ApplyLayoutMode()
        else
            -- Toggle Master Frame
            if not AzerothFriendMasterFrame then return end
            if AzerothFriendMasterFrame:IsShown() then
                AzerothFriendMasterFrame:Hide()
            else
                AzerothFriendMasterFrame:Show()
                RefreshMasterTab()
            end
        end
    end)

    btn:SetScript("OnEnter", function()
        local self = this or btn
        if not self or not GameTooltip then return end
        GameTooltip:SetOwner(self, "ANCHOR_LEFT")
        GameTooltip:AddLine("AzerothFriend Companion & Autopilot Monitor", 1, 0.82, 0)
        GameTooltip:AddLine("Active Companion: " .. COLORS.SUCCESS .. (BotCache.name or "Companion") .. COLORS.RESET, 1, 1, 1)
        GameTooltip:AddLine("State: " .. COLORS.CYAN .. (BotCache.mindset or "IDLE") .. COLORS.RESET .. " | Mode: " .. COLORS.GOLD .. string.upper(BotCache.actionMode or "travel") .. COLORS.RESET, 1, 1, 1)
        if M.watching then
            local b = SelectedBot()
            GameTooltip:AddLine("Camera on " .. ((b and b.name) or M.watchName or "?"), 0.4, 1, 0.4)
        end
        GameTooltip:AddLine(" ", 1, 1, 1)
        GameTooltip:AddLine("|cff00ccffLeft-Click:|r Toggle Master Radar HUD", 0.8, 0.8, 0.8)
        GameTooltip:AddLine("|cff00ccffRight-Click:|r Toggle Tabbed / Floating mode", 0.8, 0.8, 0.8)
        GameTooltip:AddLine("|cff00ccffDrag:|r Move button around minimap", 0.8, 0.8, 0.8)
        GameTooltip:Show()
    end)
    btn:SetScript("OnLeave", function()
        HideOwnedTooltip(this or btn)
    end)

    -- Backwards-compatibility global alias for original autopilot scripts
    setglobal("OllamaMonitorMinimapButton", btn)

    UpdateMinimapPos()
    if not GetSettings().showMinimap then
        btn:Hide()
    end
end

-- Initialize Master HUD and wire buttons
local function InitRosterControls(side)
    local buttons = {
        { "UseTarget", "Use Target", function()
            local name = AF_IsValidFriendlyTarget()
            if not name then
                print("AzerothFriend: Target a friendly owned bot first.")
                return
            end
            for _, bot in ipairs(M.bots) do
                if string.lower(bot.name) == string.lower(name) then
                    SelectBot(bot.guid, true)
                    return
                end
            end
            M.requestedBotName = name
            M.requestedBotUntil = GetTime() + 15
            M.listAt = 0
            SendChatMessage(".azerothfriend inspect " .. name)
        end },
        { "Goals", "Goals", function()
            if AFHandleSlash then AFHandleSlash("goals") end
        end },
        { "Settings", "Settings", function()
            local panel = getglobal("AzerothFriendTelemetrySettingsPanel")
            if panel:IsShown() then panel:Hide() else panel:Show() end
        end },
    }

    local panel = CreateFrame("Frame", "AzerothFriendTelemetrySettingsPanel", side)
    panel:SetPoint("BOTTOMLEFT", side, "BOTTOMLEFT", 8, 48)
    AF_SetSize(panel, 252, 128)
    panel:SetFrameStrata("DIALOG")
    SlatePanelBackdrop(panel, C_THEME.side, 0.88, C_THEME.line, C_THEME.lineAlpha)
    panel:Hide()

    local options = {
        { key = "showMinimap", label = "Minimap icon" },
        { key = "filterChat", label = "Filter protocol chat" },
        { key = "locked", label = "Lock window position" },
        { key = "showMemory", label = "Show memory details" },
    }
    for i, option in ipairs(options) do
        local key, label = option.key, option.label
        local button = CreateFrame("Button", nil, panel, "UIPanelButtonTemplate")
        AF_SetSize(button, 230, 22)
        button:SetPoint("TOPLEFT", panel, "TOPLEFT", 10, -8 - (i - 1) * 28)
        local function update()
            button:SetText(label .. (GetSettings()[key] and ": On" or ": Off"))
        end
        button:SetScript("OnShow", update)
        button:SetScript("OnClick", function()
            local settings = GetSettings()
            settings[key] = not settings[key]
            if key == "showMinimap" and AzerothFriendMinimapButton then
                if settings[key] then AzerothFriendMinimapButton:Show() else AzerothFriendMinimapButton:Hide() end
            elseif key == "showMemory" and AzerothFriendMemoryFrame then
                if settings[key] then AzerothFriendMemoryFrame:Show() else AzerothFriendMemoryFrame:Hide() end
            end
            update()
            RefreshMasterTab()
        end)
        update()
    end
    for i, entry in ipairs(buttons) do
        local button = CreateFrame("Button", "AzerothFriendTelemetry" .. entry[1], side, "UIPanelButtonTemplate")
        AF_SetSize(button, 80, 20)
        button:SetPoint("BOTTOMLEFT", side, "BOTTOMLEFT", 8 + (i - 1) * 84, 23)
        button:SetText(entry[2])
        button:SetScript("OnClick", entry[3])
    end
end

local function ShowRosterRowTooltip(self)
    local b = self and self.guid and BotByGuid(self.guid)
    if not b or not GameTooltip then return end
    GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
    GameTooltip:AddLine(string.format("|cff%s%s|r", ClassColor(b.class), b.name))
    GameTooltip:AddLine("Level " .. b.level .. " " .. ClassName(b.class), 0.8, 0.8, 0.8)
    GameTooltip:AddLine(b.zone, 0.8, 0.8, 0.8)
    local stateR, stateG, stateB = HexColor(STATE_COLORS[b.state] or "c0c0c0")
    GameTooltip:AddDoubleLine("State", b.state, 0.6, 0.6, 0.6, stateR, stateG, stateB)
    local tierR, tierG, tierB = HexColor(TIER_COLORS[b.tier] or "c0c0c0")
    GameTooltip:AddDoubleLine("Tier", b.tier, 0.6, 0.6, 0.6, tierR, tierG, tierB)
    if b.doing ~= "" then GameTooltip:AddLine(b.doing, 1, 0.82, 0, true) end
    GameTooltip:Show()
end

local function CreateRosterRow(side, i)
    local row = CreateFrame("Button", nil, side)
    row:SetHeight(34)
    row:SetPoint("TOPLEFT", listScroll, "TOPLEFT", 0, -(i - 1) * 34)
    row:SetPoint("RIGHT", listScroll, "RIGHT", 0, 0)

    local hl = row:CreateTexture(nil, "HIGHLIGHT")
    hl:SetAllPoints()
    hl:SetTexture(1, 1, 1, 0.05)

    row.sel = row:CreateTexture(nil, "BACKGROUND")
    row.sel:SetAllPoints()
    row.sel:SetTexture(C_THEME.accent[1], C_THEME.accent[2], C_THEME.accent[3], 0.16)

    row.bar = row:CreateTexture(nil, "ARTWORK")
    row.bar:SetPoint("TOPLEFT", row, "TOPLEFT", 0, 0)
    row.bar:SetPoint("BOTTOMLEFT", row, "BOTTOMLEFT", 0, 0)
    row.bar:SetWidth(3)
    row.bar:SetTexture(C_THEME.accent[1], C_THEME.accent[2], C_THEME.accent[3], 1)

    row.icon = row:CreateTexture(nil, "ARTWORK")
    AF_SetSize(row.icon, 24, 24)
    row.icon:SetPoint("LEFT", 8, 0)

    row.name = row:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
    row.name:SetPoint("TOPLEFT", row.icon, "TOPRIGHT", 6, 1)
    row.name:SetJustifyH("LEFT")

    row.level = row:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    row.level:SetPoint("TOPRIGHT", -6, -4)

    row.name:SetPoint("RIGHT", row.level, "LEFT", -6, 0)

    row.dot = row:CreateTexture(nil, "ARTWORK")
    AF_SetSize(row.dot, 6, 6)
    row.dot:SetPoint("BOTTOMLEFT", row.icon, "BOTTOMRIGHT", 6, 2)
    row.dot:SetTexture("Interface\\Buttons\\WHITE8X8")

    row.sub = row:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    row.sub:SetPoint("LEFT", row.dot, "RIGHT", 4, 0)
    row.sub:SetPoint("RIGHT", -6, 0)
    row.sub:SetHeight(12)
    row.sub:SetJustifyH("LEFT")

    local divider = row:CreateTexture(nil, "BORDER")
    divider:SetPoint("BOTTOMLEFT", 6, 0)
    divider:SetPoint("BOTTOMRIGHT", -4, 0)
    divider:SetHeight(1)
    divider:SetTexture(1, 1, 1, 0.04)

    row:SetScript("OnClick", function(s)
        local self = this or s
        if self and self.guid then SelectBot(self.guid, true) end
    end)
    row:SetScript("OnEnter", function(s)
        ShowRosterRowTooltip(this or s or row)
    end)
    row:SetScript("OnLeave", function() HideOwnedTooltip(this or row) end)
    return row
end

local function InitMasterSidebar()
    -- Multi-bot Sidebar Roster (Left 272px default, expandable to 430px)
    local side = getglobal("AzerothFriendSidebar")
    if not side then
        side = CreateFrame("Frame", "AzerothFriendSidebar", AzerothFriendMasterFrame)
        side:SetPoint("TOPLEFT", 12, -32)
        side:SetPoint("BOTTOMLEFT", 12, 12)
        side:SetWidth(SIDEBAR_WIDTH_DEFAULT)
        SlatePanelBackdrop(side, C_THEME.side, C_THEME.sideAlpha, C_THEME.line, C_THEME.lineAlpha)

        sidebarToggleBtn = CreateFrame("Button", "AzerothFriendSidebarToggleBtn", AzerothFriendMasterFrame, "UIPanelButtonTemplate")
        AF_SetSize(sidebarToggleBtn, 24, 22)
        sidebarToggleBtn:SetPoint("TOPRIGHT", side, "TOPRIGHT", -8, -6)
        sidebarToggleBtn:SetText("<<")
        sidebarToggleBtn:SetScript("OnClick", function()
            local s = GetSettings()
            s.sidebarHidden = not s.sidebarHidden
            if ApplyMasterLayout then ApplyMasterLayout() end
            if RefreshRosterList then RefreshRosterList() end
            if RefreshMasterTab then RefreshMasterTab() end
        end)
        Tooltip(sidebarToggleBtn, "Hide / Show Roster",
            "Expands or collapses the left companion roster panel without squeezing the main view.")

        local filterBox = CreateFrame("EditBox", "AzerothFriendFilterBox", side, "InputBoxTemplate")
        filterBox:SetHeight(22)
        filterBox:SetPoint("TOPLEFT", 14, -6)
        filterBox:SetPoint("TOPRIGHT", side, "TOPRIGHT", -38, -6)
        filterBox:SetAutoFocus(false)
    AF_TrackFocus(filterBox)
        filterBox:SetScript("OnEscapePressed", function()
        local self = this self:ClearFocus() end)
        filterBox:SetScript("OnEnterPressed", function()
        local self = this self:ClearFocus() end)
        Placeholder(filterBox, "Search name, zone, state...")
        AF_HookScript(filterBox, "OnTextChanged", function(s)
            local self = this or s
            M.filter = self:GetText() or ""
            RefreshRosterList()
        end)

        local chipW = math.floor((272 - 20 - 3 * 4) / 4)
        for i, chip in ipairs(CHIPS) do
            local c = CreateFrame("Button", nil, side)
            AF_SetSize(c, chipW, 20)
            if i == 1 then
                c:SetPoint("TOPLEFT", 10, -32)
            else
                c:SetPoint("LEFT", chips[i - 1], "RIGHT", 4, 0)
            end
            c.text = c:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
            c.text:SetPoint("CENTER", c, "CENTER", 0, 0)
            c.chip = chip
            local hl = c:CreateTexture(nil, "HIGHLIGHT")
            hl:SetAllPoints()
            hl:SetTexture(1, 1, 1, 0.06)
            c:SetScript("OnClick", function()
                local button = this or c
                local filter = button and button.chip
                if not filter then return end
                M.chip = (M.chip ~= filter.key) and filter.key or nil
                UpdateChips()
                RefreshRosterList()
            end)
            c:SetScript("OnEnter", function()
                local self = this or c
                local filter = self and self.chip
                if not filter or not GameTooltip then return end
                GameTooltip:SetOwner(self, "ANCHOR_TOP")
                GameTooltip:AddLine(filter.label, 1, 1, 1)
                GameTooltip:AddLine("Show only bots in this state. Click again to show all.", 0.8, 0.8, 0.8, true)
                GameTooltip:Show()
            end)
            c:SetScript("OnLeave", function() HideOwnedTooltip(this or c) end)
            chips[i] = c
        end

        listScroll = CreateFrame("ScrollFrame", "AzerothFriendRosterScroll", side, "FauxScrollFrameTemplate")
        listScroll:SetPoint("TOPLEFT", 0, -58)
        listScroll:SetPoint("BOTTOMRIGHT", -26, 48)
        sidebarTopDivider = AddAccentDivider(side, C_THEME.line[1], C_THEME.line[2], C_THEME.line[3], 0.45)
        if sidebarTopDivider then
            sidebarTopDivider:SetPoint("TOPLEFT", side, "TOPLEFT", 6, -55)
            sidebarTopDivider:SetPoint("TOPRIGHT", side, "TOPRIGHT", -6, -55)
        end
        sidebarBotDivider = AddAccentDivider(side, C_THEME.line[1], C_THEME.line[2], C_THEME.line[3], 0.45)
        if sidebarBotDivider then
            sidebarBotDivider:SetPoint("BOTTOMLEFT", side, "BOTTOMLEFT", 6, 46)
            sidebarBotDivider:SetPoint("BOTTOMRIGHT", side, "BOTTOMRIGHT", -6, 46)
        end
        InitRosterControls(side)
        listScroll:SetScript("OnVerticalScroll", function()
            FauxScrollFrame_OnVerticalScroll(34, RefreshRosterList)
        end)

        countText = side:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
        countText:SetPoint("BOTTOMLEFT", 10, 8)

        refreshButton = CreateFrame("Button", nil, side)
        AF_SetSize(refreshButton, 16, 16)
        refreshButton:SetPoint("BOTTOMRIGHT", -8, 6)
        refreshButton:SetNormalTexture("Interface\\Buttons\\UI-RefreshButton")
        refreshButton:SetHighlightTexture("Interface\\Buttons\\ButtonHilight-Square", "ADD")
        refreshButton:SetScript("OnClick", function()
            M.listAt = 0
            if AF_HasAddonChannel() then
                AF_SendMonitorAddon("LIST")
            else
                SendChatMessage(".azerothfriend bots")
            end
        end)

        listEmpty = side:CreateFontString(nil, "OVERLAY", "GameFontDisable")
        listEmpty:SetPoint("TOPLEFT", 16, -72)
        listEmpty:SetPoint("RIGHT", -16, 0)
        listEmpty:SetJustifyH("LEFT")
        listEmpty:SetJustifyV("TOP")

        for i = 1, 14 do
            rows[i] = CreateRosterRow(side, i)
        end
        if AF_EnableMouseWheelScroll then
            AF_EnableMouseWheelScroll(listScroll, 34, rows)
        end
    end
end

local function InitMasterBotCard()
    -- Selected Bot Card (Top of Main Area)
    local card = getglobal("AzerothFriendSelectedBotCard")
    if not card then
        card = CreateFrame("Frame", "AzerothFriendSelectedBotCard", AzerothFriendMasterFrame)
        card:SetPoint("TOPLEFT", 296, -32)
        card:SetPoint("TOPRIGHT", -24, -32)
        card:SetHeight(36)
        SlatePanelBackdrop(card, C_THEME.side, 0.52, C_THEME.line, C_THEME.lineAlpha)

        cardIcon = card:CreateTexture(nil, "ARTWORK")
        AF_SetSize(cardIcon, 28, 28)
        cardIcon:SetPoint("LEFT", 6, 0)

        cardName = card:CreateFontString(nil, "OVERLAY", "GameFontNormalLarge")
        cardName:SetPoint("TOPLEFT", cardIcon, "TOPRIGHT", 8, 2)
        cardName:SetJustifyH("LEFT")

        cardRoleText = card:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        cardRoleText:SetPoint("LEFT", cardName, "RIGHT", 6, 0)
        cardRoleText:SetJustifyH("LEFT")

        cardSub = card:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        cardSub:SetPoint("BOTTOMLEFT", cardIcon, "BOTTOMRIGHT", 8, -1)
        cardSub:SetJustifyH("LEFT")

        cardDoing = card:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
        cardDoing:SetPoint("LEFT", cardSub, "RIGHT", 12, 0)
        cardDoing:SetPoint("RIGHT", card, "RIGHT", -232, 0)
        cardDoing:SetHeight(14)
        cardDoing:SetJustifyH("LEFT")

        cardHpBar = CreateFrame("StatusBar", nil, card)
        AF_SetSize(cardHpBar, 86, 6)
        cardHpBar:SetPoint("TOPRIGHT", card, "TOPRIGHT", -136, -6)
        if cardHpBar.SetStatusBarTexture then
            cardHpBar:SetStatusBarTexture("Interface\\TargetingFrame\\UI-StatusBar")
            cardHpBar:SetStatusBarColor(0.20, 0.85, 0.35, 0.90)
            cardHpBar:SetMinMaxValues(0, 100)
            cardHpBar:SetValue(100)
        end
        cardHpBar:Hide()

        cardMpBar = CreateFrame("StatusBar", nil, card)
        AF_SetSize(cardMpBar, 86, 5)
        cardMpBar:SetPoint("TOPLEFT", cardHpBar, "BOTTOMLEFT", 0, -2)
        if cardMpBar.SetStatusBarTexture then
            cardMpBar:SetStatusBarTexture("Interface\\TargetingFrame\\UI-StatusBar")
            cardMpBar:SetStatusBarColor(0.25, 0.55, 0.95, 0.90)
            cardMpBar:SetMinMaxValues(0, 100)
            cardMpBar:SetValue(100)
        end
        cardMpBar:Hide()

        cardVitalsText = card:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        cardVitalsText:SetPoint("TOPLEFT", cardMpBar, "BOTTOMLEFT", 0, -2)
        cardVitalsText:SetJustifyH("LEFT")
        cardVitalsText:Hide()

        statePill = CreateFrame("Frame", nil, card)
        statePill:SetHeight(16)
        statePill:SetPoint("TOPRIGHT", -6, -3)
        statePillText = statePill:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        statePillText:SetPoint("CENTER", statePill, "CENTER", 0, 0)

        tierText = card:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
        tierText:SetPoint("TOPRIGHT", statePill, "BOTTOMRIGHT", 0, -2)
    end
end

local function InitMasterActionButtons()
    -- Row 2 Monitor Action Buttons (y = -98, below Automatic status row)
    if not followButton then
        followButton = CreateFrame("Button", "AzerothFriendBtnFollowCam", AzerothFriendMasterFrame, "UIPanelButtonTemplate")
        AF_SetSize(followButton, 96, 22)
        followButton:SetPoint("TOPLEFT", 296, -98)
        followButton:SetText("Follow cam")
        followButton:SetScript("OnClick", function()
            if M.watching then
                AF_SendMonitorAddon("UNWATCH")
            elseif M.selected and tonumber(M.selected) then
                AF_SendMonitorAddon("WATCH\t" .. M.selected)
            end
        end)
        Tooltip(followButton, "Follow camera", "Your camera follows the bot. Your own character stays where it is.")

        gotoButton = CreateFrame("Button", "AzerothFriendBtnGoto", AzerothFriendMasterFrame, "UIPanelButtonTemplate")
        AF_SetSize(gotoButton, 76, 22)
        gotoButton:SetPoint("LEFT", followButton, "RIGHT", 4, 0)
        gotoButton:SetText("Teleport")
        gotoButton:SetScript("OnClick", function()
            if M.selected and tonumber(M.selected) then
                AF_SendMonitorAddon("GOTO\t" .. M.selected)
            end
        end)
        Tooltip(gotoButton, "Teleport to", "Moves your character to the selected bot.")

        replanButton = CreateFrame("Button", "AzerothFriendBtnReplan", AzerothFriendMasterFrame, "UIPanelButtonTemplate")
        AF_SetSize(replanButton, 76, 22)
        replanButton:SetPoint("LEFT", gotoButton, "RIGHT", 4, 0)
        replanButton:SetText("Replan")
        replanButton:SetScript("OnClick", function()
            local b = SelectedBot()
            if b then
                AF_SendMonitorAddon("CMD\treplan\t" .. b.name)
            end
        end)
        Tooltip(replanButton, "Replan now", "Asks the AI model for new planning orders straight away.")

        statusButton = CreateFrame("Button", "AzerothFriendBtnStatus", AzerothFriendMasterFrame, "UIPanelButtonTemplate")
        AF_SetSize(statusButton, 88, 22)
        statusButton:SetPoint("LEFT", replanButton, "RIGHT", 4, 0)
        statusButton:SetText("Status chat")
        statusButton:SetScript("OnClick", function()
            local b = SelectedBot()
            if b then
                SendChatMessage(".azerothfriend bot " .. b.name .. " status")
            end
        end)
        Tooltip(statusButton, "Status to chat", "Prints the bot's live alive/combat status via .azerothfriend bot <name> status.")

        if AzerothFriendBtnSync then
            AzerothFriendBtnSync:ClearAllPoints()
            AzerothFriendBtnSync:SetPoint("LEFT", statusButton, "RIGHT", 4, 0)
        end

    end
end

local function InitMasterActionsPanel()
    -- Dedicated Interactive Actions Panel (Tab 4) with Checkbox Catalog
    local actionsPanel = CreateFrame("Frame", "AzerothFriendActionsPanel", AzerothFriendMasterFrame)
    actionsPanel:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", 296, -144)
    actionsPanel:SetPoint("BOTTOMRIGHT", AzerothFriendMasterFrame, "BOTTOMRIGHT", -20, 44)
    actionsPanel:Hide()

    local pipelineHeader = actionsPanel:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    pipelineHeader:SetPoint("TOPLEFT", 4, -2)
    pipelineHeader:SetText(COLORS.HEADER .. "Active Action Execution Pipeline" .. COLORS.RESET)

    local pipelineStatus = actionsPanel:CreateFontString("AzerothFriendActionsPipelineStatus", "OVERLAY", "GameFontHighlightSmall")
    pipelineStatus:SetPoint("TOPLEFT", pipelineHeader, "BOTTOMLEFT", 0, -4)
    pipelineStatus:SetPoint("RIGHT", actionsPanel, "RIGHT", -8, 0)
    pipelineStatus:SetJustifyH("LEFT")

    local actDiv = AddAccentDivider(actionsPanel, C_THEME.accent[1], C_THEME.accent[2], C_THEME.accent[3], 0.35)
    if actDiv then
        actDiv:SetPoint("TOPLEFT", pipelineStatus, "BOTTOMLEFT", 0, -6)
        actDiv:SetPoint("RIGHT", actionsPanel, "RIGHT", -8, 0)
    end

    -- Tactical Action Recommendation row
    local actionLabel = actionsPanel:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
    actionLabel:SetPoint("TOPLEFT", pipelineStatus, "BOTTOMLEFT", 0, -14)
    actionLabel:SetText(COLORS.LABEL .. "Suggested Actions (AI tactical recommendation):" .. COLORS.RESET)

    local actionEdit = CreateFrame("EditBox", "AzerothFriendActionEdit", actionsPanel, "InputBoxTemplate")
    actionEdit:SetHeight(22)
    actionEdit:SetPoint("TOPLEFT", actionLabel, "BOTTOMLEFT", 4, -4)
    actionEdit:SetPoint("TOPRIGHT", actionsPanel, "TOPRIGHT", -180, 0)
    actionEdit:SetAutoFocus(false)
    AF_TrackFocus(actionEdit)
    actionEdit:SetMaxLetters(500)
    actionEdit:SetScript("OnEscapePressed", function()
        local self = this self:ClearFocus() end)

    local actionRun = CreateFrame("Button", "AzerothFriendActionRunBtn", actionsPanel, "UIPanelButtonTemplate")
    AF_SetSize(actionRun, 86, 22)
    actionRun:SetText("Run Action")
    actionRun:SetPoint("LEFT", actionEdit, "RIGHT", 6, 0)
    actionRun:SetScript("OnClick", function()
        local text = Trim(actionEdit:GetText())
        if text == "" then return end
        local botName = BotCache.name
        if botName and botName ~= "" then
            SendChatMessage(".af action " .. botName .. " " .. text)
        else
            SendChatMessage(".af action " .. text)
        end
        actionEdit:ClearFocus()
        print(COLORS.SUCCESS .. "AzerothFriend: " .. COLORS.RESET .. "Dispatched action: " .. text)
    end)

    local actionSuggest = CreateFrame("Button", "AzerothFriendActionSuggestBtn", actionsPanel, "UIPanelButtonTemplate")
    AF_SetSize(actionSuggest, 76, 22)
    actionSuggest:SetText("Suggest")
    actionSuggest:SetPoint("LEFT", actionRun, "RIGHT", 4, 0)
    actionSuggest:SetScript("OnClick", function()
        AFRequestSuggestions("actions")
    end)

    local actionSummaryText = actionsPanel:CreateFontString("AzerothFriendActionSummaryText", "OVERLAY", "GameFontHighlightSmall")
    actionSummaryText:SetPoint("TOPLEFT", actionEdit, "BOTTOMLEFT", -4, -4)
    actionSummaryText:SetPoint("RIGHT", actionsPanel, "RIGHT", -8, 0)
    actionSummaryText:SetJustifyH("LEFT")
    actionSummaryText:SetText(COLORS.MUTED .. "Click 'Suggest' to get fresh AI recommended actions." .. COLORS.RESET)

    local goalStatusText = actionsPanel:CreateFontString("AzerothFriendGoalStatusText", "OVERLAY", "GameFontHighlightSmall")
    goalStatusText:SetPoint("TOPLEFT", actionSummaryText, "BOTTOMLEFT", 0, -4)
    goalStatusText:SetPoint("RIGHT", actionsPanel, "RIGHT", -8, 0)
    goalStatusText:SetJustifyH("LEFT")
    goalStatusText:SetText(COLORS.MUTED .. "Awaiting goal telemetry..." .. COLORS.RESET)

    if AFFavorites and AFFavorites.AttachPanel then
        AFFavorites.AttachPanel(actionsPanel, goalStatusText)
    end

    local footerNote = actionsPanel:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    footerNote:SetPoint("BOTTOMLEFT", actionsPanel, "BOTTOMLEFT", 4, 4)
    footerNote:SetText(COLORS.MUTED .. "* Mindset is chosen by the agent and shown read-only." .. COLORS.RESET)
end

local function InitMasterApiPanel()
    -- Dedicated Bot API v1 panel. Inputs only dispatch existing server commands;
    -- every contract, permission flag and result shown below comes from telemetry.
    local apiPanel = CreateFrame("Frame", "AzerothFriendApiPanel", AzerothFriendMasterFrame)
    apiPanel:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", 296, -144)
    apiPanel:SetPoint("BOTTOMRIGHT", AzerothFriendMasterFrame, "BOTTOMRIGHT", -20, 44)
    apiPanel:Hide()

    local apiHeader = apiPanel:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    apiHeader:SetPoint("TOPLEFT", 4, -2)
    apiHeader:SetText(COLORS.HEADER .. "Playerbot Semantic Bot API v1" .. COLORS.RESET)

    local apiStatus = apiPanel:CreateFontString("AzerothFriendApiStatusText", "OVERLAY", "GameFontHighlightSmall")
    apiStatus:SetPoint("TOPLEFT", apiHeader, "BOTTOMLEFT", 0, -3)
    apiStatus:SetPoint("RIGHT", apiPanel, "RIGHT", -8, 0)
    apiStatus:SetJustifyH("LEFT")
    apiStatus:SetText(COLORS.MUTED .. "Awaiting server Bot API telemetry..." .. COLORS.RESET)

    local capabilityLabel = apiPanel:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    capabilityLabel:SetPoint("TOPLEFT", apiStatus, "BOTTOMLEFT", 0, -8)
    capabilityLabel:SetText(COLORS.LABEL .. "Capability" .. COLORS.RESET)

    local capabilityEdit = CreateFrame("EditBox", "AzerothFriendApiCapabilityEdit", apiPanel, "InputBoxTemplate")
    AF_SetSize(capabilityEdit, 145, 22)
    capabilityEdit:SetPoint("LEFT", capabilityLabel, "RIGHT", 8, 0)
    capabilityEdit:SetAutoFocus(false)
    AF_TrackFocus(capabilityEdit)
    capabilityEdit:SetMaxLetters(64)
    capabilityEdit:SetScript("OnEscapePressed", function()
        local self = this self:ClearFocus() end)

    local describeButton = CreateFrame("Button", nil, apiPanel, "UIPanelButtonTemplate")
    AF_SetSize(describeButton, 78, 22)
    describeButton:SetPoint("LEFT", capabilityEdit, "RIGHT", 6, 0)
    describeButton:SetText("Describe")
    describeButton:SetScript("OnClick", function()
        local capability = string.lower(Trim(capabilityEdit:GetText()))
        if capability == "" or not AF_Match(capability, "^[%w_%-]+$") then
            print(COLORS.ALERT .. "AzerothFriend: Enter one exact capability name from the index." .. COLORS.RESET)
            return
        end
        BotCache.catalogSilenceUntil = GetTime() + 6
        SendChatMessage(".af catalog describe " .. capability .. " " .. tostring(BotCache.name or ""))
        capabilityEdit:ClearFocus()
    end)

    local refreshCatalog = CreateFrame("Button", nil, apiPanel, "UIPanelButtonTemplate")
    AF_SetSize(refreshCatalog, 102, 22)
    refreshCatalog:SetPoint("LEFT", describeButton, "RIGHT", 4, 0)
    refreshCatalog:SetText("Refresh Catalog")
    refreshCatalog:SetScript("OnClick", RequestBotApiCatalog)

    local pinFavButton = CreateFrame("Button", "AzerothFriendApiPinFavButton", apiPanel, "UIPanelButtonTemplate")
    AF_SetSize(pinFavButton, 68, 22)
    pinFavButton:SetPoint("LEFT", refreshCatalog, "RIGHT", 4, 0)
    pinFavButton:SetText("Pin Fav")
    pinFavButton:SetScript("OnClick", function()
        if not AFFavorites or not AFFavorites.Add then return end
        local capability = Trim(capabilityEdit:GetText())
        local pEdit = getglobal("AzerothFriendApiParamsEdit")
        local params = pEdit and Trim(pEdit:GetText()) or ""
        local combined = capability
        if params ~= "" and params ~= "{}" then
            combined = capability .. " " .. params
        end
        AFFavorites.Add(combined)
    end)

    local paramsLabel = apiPanel:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    paramsLabel:SetPoint("TOPLEFT", capabilityLabel, "BOTTOMLEFT", 0, -10)
    paramsLabel:SetText(COLORS.LABEL .. "JSON params" .. COLORS.RESET)

    local runButton = CreateFrame("Button", "AzerothFriendApiRunButton", apiPanel, "UIPanelButtonTemplate")
    AF_SetSize(runButton, 105, 22)
    runButton:SetPoint("RIGHT", apiPanel, "RIGHT", -8, 0)
    runButton:SetPoint("TOP", paramsLabel, "TOP", 0, 5)
    runButton:SetText("Shift + Run")

    local paramsEdit = CreateFrame("EditBox", "AzerothFriendApiParamsEdit", apiPanel, "InputBoxTemplate")
    paramsEdit:SetHeight(22)
    paramsEdit:SetPoint("LEFT", paramsLabel, "RIGHT", 10, 0)
    paramsEdit:SetPoint("RIGHT", runButton, "LEFT", -6, 0)
    paramsEdit:SetAutoFocus(false)
    AF_TrackFocus(paramsEdit)
    paramsEdit:SetMaxLetters(180)
    paramsEdit:SetText("{}")
    paramsEdit:SetScript("OnEscapePressed", function()
        local self = this self:ClearFocus() end)
    runButton:SetScript("OnClick", function()
        if not IsShiftKeyDown() then
            print(COLORS.WARNING .. "AzerothFriend: Hold Shift while clicking Run to confirm a manual capability call." .. COLORS.RESET)
            return
        end
        local capability = string.lower(Trim(capabilityEdit:GetText()))
        local params = Trim(paramsEdit:GetText())
        if capability == "" or not AF_Match(capability, "^[%w_%-]+$") then
            print(COLORS.ALERT .. "AzerothFriend: Enter one exact capability name before running it." .. COLORS.RESET)
            return
        end
        if params == "" then params = "{}" end
        if not AF_Match(params, "^%b{}$") then
            print(COLORS.ALERT .. "AzerothFriend: Parameters must be one JSON object, for example {\"seconds\":5}." .. COLORS.RESET)
            return
        end
        SendChatMessage(".af run " .. tostring(BotCache.name or "") .. " " .. capability .. " " .. params)
        capabilityEdit:ClearFocus()
        paramsEdit:ClearFocus()
        print(COLORS.SUCCESS .. "AzerothFriend: Manual Bot API request sent; awaiting server outcome telemetry." .. COLORS.RESET)
    end)
    runButton:SetScript("OnEnter", function()
        local self = this or runButton
        if not self or not GameTooltip then return end
        GameTooltip:SetOwner(self, "ANCHOR_TOP")
        GameTooltip:AddLine("Manual Bot API Call", 1, 0.82, 0)
        GameTooltip:AddLine("Hold Shift and click to dispatch through .af run.", 1, 1, 1)
        GameTooltip:AddLine("The server still enforces ownership, control revision, preconditions, and playerbot binding.", 0.7, 0.7, 0.7, true)
        GameTooltip:Show()
    end)
    runButton:SetScript("OnLeave", function() HideOwnedTooltip(this or runButton) end)

    local apiHint = apiPanel:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    apiHint:SetPoint("TOPLEFT", paramsLabel, "BOTTOMLEFT", 0, -7)
    apiHint:SetText("Describe before Run. Dispatch acknowledgement is not proof of a verified world-state change.")

    local apiScroll = CreateFrame("ScrollFrame", "AzerothFriendApiContractScroll", apiPanel, "UIPanelScrollFrameTemplate")
    apiScroll:SetPoint("TOPLEFT", apiHint, "BOTTOMLEFT", 0, -7)
    apiScroll:SetPoint("BOTTOMRIGHT", apiPanel, "BOTTOMRIGHT", -24, 2)
    local apiBodyFrame = CreateFrame("Frame", "AzerothFriendApiContractBodyFrame", apiScroll)
    AF_SetSize(apiBodyFrame, 570, 180)
    local apiBody = apiBodyFrame:CreateFontString("AzerothFriendApiContractBodyFrameText", "OVERLAY", "GameFontHighlightSmall")
    apiBody:SetPoint("TOPLEFT", 0, 0)
    apiBody:SetWidth(570)
    apiBody:SetJustifyH("LEFT")
    apiBody:SetJustifyV("TOP")
    apiScroll:SetScrollChild(apiBodyFrame)
    if AF_EnableMouseWheelScroll then
        AF_EnableMouseWheelScroll(apiScroll)
    end
end

local function InitMasterPartyPanel()
    local panel = CreateFrame("Frame", "AzerothFriendPartyPanel", AzerothFriendMasterFrame)
    panel:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", 296, -154)
    panel:SetPoint("BOTTOMRIGHT", AzerothFriendMasterFrame, "BOTTOMRIGHT", -24, 44)
    SlatePanelBackdrop(panel, C_THEME.side, 0.36, C_THEME.line, C_THEME.lineAlpha)
    panel:Hide()

    M.partySelector = M.partySelector or "@all"
    M.partyToggles = M.partyToggles or { aoe = true, auto_cc = true, focus_fire = false, kite = false }
    M.partyFormation = M.partyFormation or "follow"
    M.partyStance = M.partyStance or "automatic"

    local header = panel:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    header:SetPoint("TOPLEFT", 10, -8)
    header:SetText(COLORS.HEADER .. "Party & Role Orders" .. COLORS.RESET .. COLORS.MUTED .. "  (Translucent Slate Controls)" .. COLORS.RESET)

    local statusLine = panel:CreateFontString("AzerothFriendPartyStatusText", "OVERLAY", "GameFontHighlightSmall")
    statusLine:SetPoint("TOPLEFT", header, "BOTTOMLEFT", 0, -4)
    statusLine:SetPoint("RIGHT", panel, "RIGHT", -10, 0)
    statusLine:SetJustifyH("LEFT")
    statusLine:SetText(COLORS.MUTED .. "Select a role target (@all/@tank/@heal/@dps/@melee/@ranged) and issue orders." .. COLORS.RESET)

    local function SetPartyStatus(msg)
        if statusLine then statusLine:SetText(msg) end
    end

    local function ForEachPartyTarget(fn)
        local b = SelectedBot()
        if M.partySelector == "@all" and table.getn(M.bots) > 0 then
            for _, bot in ipairs(M.bots) do
                if bot and bot.name and bot.name ~= "" then
                    fn(bot.name)
                end
            end
        elseif b and b.name and b.name ~= "" then
            fn(b.name)
        elseif BotCache.name and BotCache.name ~= "" then
            fn(BotCache.name)
        else
            SetPartyStatus(COLORS.ALERT .. "Select a companion in the roster first." .. COLORS.RESET)
        end
    end

    local ordersContainer = CreateFrame("Frame", "AzerothFriendPartyOrdersView", panel)
    ordersContainer:SetPoint("TOPLEFT", panel, "TOPLEFT", 10, -70)
    ordersContainer:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", -10, 8)

    -- 1. Role Selector Pills
    local roleLabel = ordersContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    roleLabel:SetPoint("TOPLEFT", ordersContainer, "TOPLEFT", 0, -2)
    roleLabel:SetText(COLORS.SUBHEADER .. "Target Role:" .. COLORS.RESET)

    local rolePills = {}
    local selectors = { "@all", "@tank", "@heal", "@dps", "@melee", "@ranged" }
    local prevPill = nil
    for _, sel in ipairs(selectors) do
        local sVal = sel
        local pill = CreateFrame("Button", nil, ordersContainer, "UIPanelButtonTemplate")
        AF_SetSize(pill, 66, 20)
        if not prevPill then
            pill:SetPoint("TOPLEFT", roleLabel, "BOTTOMLEFT", 0, -4)
        else
            pill:SetPoint("LEFT", prevPill, "RIGHT", 4, 0)
        end
        pill:SetText(sVal)
        pill:SetScript("OnClick", function()
            M.partySelector = sVal
            if RefreshPartyPanel then RefreshPartyPanel() end
            SetPartyStatus(COLORS.CYAN .. "Active role target: " .. COLORS.VALUE .. sVal .. COLORS.RESET)
        end)
        rolePills[sVal] = pill
        prevPill = pill
    end

    -- 2. Party & Role Order Buttons
    local orderLabel = ordersContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    orderLabel:SetPoint("TOPLEFT", rolePills["@all"], "BOTTOMLEFT", 0, -10)
    orderLabel:SetText(COLORS.SUBHEADER .. "Role Orders:" .. COLORS.RESET)

    local orderDefs = {
        { label = "Ready Check", fn = function()
            SendChatMessage(".af party_ready " .. (M.partySelector or "@all"))
            SetPartyStatus(COLORS.SUCCESS .. "Dispatched Ready Check for " .. (M.partySelector or "@all") .. "." .. COLORS.RESET)
        end },
        { label = "Cancel", fn = function()
            SendChatMessage(".af cancel " .. (M.partySelector or "@all"))
            SetPartyStatus(COLORS.WARNING .. "Cancelled pending orders for " .. (M.partySelector or "@all") .. "." .. COLORS.RESET)
        end },
        { label = "Follow", action = "follow" },
        { label = "Stay", action = "stay" },
        { label = "Attack", action = "attack_my_target" },
        { label = "Pull", action = "pull" },
        { label = "Flee", action = "flee" },
        { label = "Rest", action = "eat_drink" },
    }
    local prevOrder = nil
    local row1Start = nil
    for idx, od in ipairs(orderDefs) do
        local item = od
        local btn = CreateFrame("Button", nil, ordersContainer, "UIPanelButtonTemplate")
        AF_SetSize(btn, 78, 22)
        if idx == 1 then
            btn:SetPoint("TOPLEFT", orderLabel, "BOTTOMLEFT", 0, -4)
            row1Start = btn
        elseif idx == 5 then
            btn:SetPoint("TOPLEFT", row1Start, "BOTTOMLEFT", 0, -4)
        else
            btn:SetPoint("LEFT", prevOrder, "RIGHT", 4, 0)
        end
        btn:SetText(item.label)
        btn:SetScript("OnClick", function()
            if item.fn then
                item.fn()
            else
                SendChatMessage(".af order " .. (M.partySelector or "@all") .. " " .. item.action)
                SetPartyStatus(COLORS.SUCCESS .. "Order [" .. (M.partySelector or "@all") .. "] -> " .. item.action .. "." .. COLORS.RESET)
            end
        end)
        prevOrder = btn
    end

    -- 3. Tactical Strategy Toggles
    local stratLabel = ordersContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    stratLabel:SetPoint("TOPLEFT", row1Start, "BOTTOMLEFT", 0, -34)
    stratLabel:SetText(COLORS.SUBHEADER .. "Tactical Toggles:" .. COLORS.RESET)

    local toggleBtns = {}
    local toggleDefs = {
        { key = "aoe",        label = "AoE" },
        { key = "auto_cc",    label = "Auto CC" },
        { key = "focus_fire", label = "Focus Fire" },
        { key = "kite",       label = "Kite" },
    }
    local prevTog = nil
    for _, td in ipairs(toggleDefs) do
        local def = td
        local tb = CreateFrame("Button", nil, ordersContainer, "UIPanelButtonTemplate")
        AF_SetSize(tb, 94, 22)
        if not prevTog then
            tb:SetPoint("TOPLEFT", stratLabel, "BOTTOMLEFT", 0, -4)
        else
            tb:SetPoint("LEFT", prevTog, "RIGHT", 4, 0)
        end
        tb:SetScript("OnClick", function()
            local nextState = not M.partyToggles[def.key]
            M.partyToggles[def.key] = nextState
            local modeWord = nextState and "on" or "off"
            ForEachPartyTarget(function(name)
                SendChatMessage(".af run " .. name .. " " .. def.key .. " " .. modeWord)
            end)
            if RefreshPartyPanel then RefreshPartyPanel() end
            SetPartyStatus(COLORS.CYAN .. def.label .. ": " .. (nextState and "ON" or "OFF") .. COLORS.RESET)
        end)
        toggleBtns[def.key] = tb
        prevTog = tb
    end

    -- 4. Formations & Stances
    local formLabel = ordersContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    formLabel:SetPoint("TOPLEFT", toggleBtns["aoe"], "BOTTOMLEFT", 0, -10)
    formLabel:SetText(COLORS.SUBHEADER .. "Formations:" .. COLORS.RESET)

    local formBtns = {}
    local formations = { "default", "near", "far", "circle", "line", "chaos" }
    local prevForm = nil
    for _, fm in ipairs(formations) do
        local fName = fm
        local fb = CreateFrame("Button", nil, ordersContainer, "UIPanelButtonTemplate")
        AF_SetSize(fb, 66, 20)
        if not prevForm then
            fb:SetPoint("TOPLEFT", formLabel, "BOTTOMLEFT", 0, -4)
        else
            fb:SetPoint("LEFT", prevForm, "RIGHT", 4, 0)
        end
        fb:SetText(string.upper(string.sub(fName, 1, 1)) .. string.sub(fName, 2))
        fb:SetScript("OnClick", function()
            M.partyFormation = fName
            SendChatMessage(".af order " .. (M.partySelector or "@all") .. " formation " .. fName)
            if RefreshPartyPanel then RefreshPartyPanel() end
            SetPartyStatus(COLORS.SUCCESS .. "Formation set to " .. fName .. "." .. COLORS.RESET)
        end)
        formBtns[fName] = fb
        prevForm = fb
    end

    local stanceLabel = ordersContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    stanceLabel:SetPoint("TOPLEFT", formBtns["default"], "BOTTOMLEFT", 0, -10)
    stanceLabel:SetText(COLORS.SUBHEADER .. "Stances (Mode):" .. COLORS.RESET)

    local stanceBtns = {}
    local stances = { "combat", "travel", "idle", "social", "automatic" }
    local prevStance = nil
    for _, stName in ipairs(stances) do
        local sMode = stName
        local sb = CreateFrame("Button", nil, ordersContainer, "UIPanelButtonTemplate")
        AF_SetSize(sb, 78, 20)
        if not prevStance then
            sb:SetPoint("TOPLEFT", stanceLabel, "BOTTOMLEFT", 0, -4)
        else
            sb:SetPoint("LEFT", prevStance, "RIGHT", 4, 0)
        end
        sb:SetText(string.upper(string.sub(sMode, 1, 1)) .. string.sub(sMode, 2))
        sb:SetScript("OnClick", function()
            M.partyStance = sMode
            ForEachPartyTarget(function(name)
                SendChatMessage(".af mode " .. name .. " " .. sMode)
            end)
            if RefreshPartyPanel then RefreshPartyPanel() end
            SetPartyStatus(COLORS.SUCCESS .. "Stance set to " .. sMode .. "." .. COLORS.RESET)
        end)
        stanceBtns[sMode] = sb
        prevStance = sb
    end

    -- 5. Camp & Upkeep
    local upkeepLabel = ordersContainer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    upkeepLabel:SetPoint("TOPLEFT", stanceBtns["combat"], "BOTTOMLEFT", 0, -10)
    upkeepLabel:SetText(COLORS.SUBHEADER .. "Camp & Upkeep:" .. COLORS.RESET)

    local upkeepDefs = {
        { label = "Repair", fn = function()
            ForEachPartyTarget(function(name) SendChatMessage(".af run " .. name .. " repair") end)
            SetPartyStatus(COLORS.SUCCESS .. "Dispatched Repair errand." .. COLORS.RESET)
        end },
        { label = "Sell Junk", fn = function()
            ForEachPartyTarget(function(name) SendChatMessage(".af run " .. name .. " sell_junk") end)
            SetPartyStatus(COLORS.SUCCESS .. "Dispatched Sell Junk errand." .. COLORS.RESET)
        end },
        { label = "Rebuff", fn = function()
            SendChatMessage(".af order " .. (M.partySelector or "@all") .. " rebuff")
            SetPartyStatus(COLORS.SUCCESS .. "Order [" .. (M.partySelector or "@all") .. "] -> rebuff." .. COLORS.RESET)
        end },
        { label = "Accept Quests", fn = function()
            ForEachPartyTarget(function(name) SendChatMessage(".af run " .. name .. " accept_all_quests") end)
            SetPartyStatus(COLORS.SUCCESS .. "Dispatched accept_all_quests." .. COLORS.RESET)
        end },
    }
    local prevUp = nil
    local firstUpBtn = nil
    for _, ud in ipairs(upkeepDefs) do
        local item = ud
        local ub = CreateFrame("Button", nil, ordersContainer, "UIPanelButtonTemplate")
        AF_SetSize(ub, 102, 22)
        if not prevUp then
            ub:SetPoint("TOPLEFT", upkeepLabel, "BOTTOMLEFT", 0, -4)
            firstUpBtn = ub
        else
            ub:SetPoint("LEFT", prevUp, "RIGHT", 4, 0)
        end
        ub:SetText(item.label)
        ub:SetScript("OnClick", item.fn)
        prevUp = ub
    end

    local quickEconDefs = {
        { label = "Bank", fn = function()
            ForEachPartyTarget(function(name) SendChatMessage(".af run " .. name .. " bank") end)
            SetPartyStatus(COLORS.SUCCESS .. "Dispatched Bank errand." .. COLORS.RESET)
        end },
        { label = "Mail", fn = function()
            ForEachPartyTarget(function(name) SendChatMessage(".af run " .. name .. " mail") end)
            SetPartyStatus(COLORS.SUCCESS .. "Dispatched Mail check." .. COLORS.RESET)
        end },
        { label = "Craft", fn = function()
            if AFShowInspector then AFShowInspector("craft") end
        end },
        { label = "Auction", fn = function()
            ForEachPartyTarget(function(name) SendChatMessage(".af run " .. name .. " ah_look") end)
            SetPartyStatus(COLORS.CYAN .. "Dispatched Auction House check." .. COLORS.RESET)
        end },
        { label = "Inspector", fn = function()
            if AFShowInspector then AFShowInspector("gear") end
        end },
    }
    local prevQE = nil
    for _, qed in ipairs(quickEconDefs) do
        local item = qed
        local qb = CreateFrame("Button", nil, ordersContainer, "UIPanelButtonTemplate")
        AF_SetSize(qb, 78, 20)
        if not prevQE then
            qb:SetPoint("TOPLEFT", firstUpBtn, "BOTTOMLEFT", 0, -6)
        else
            qb:SetPoint("LEFT", prevQE, "RIGHT", 4, 0)
        end
        qb:SetText(item.label)
        qb:SetScript("OnClick", item.fn)
        prevQE = qb
    end

    if AFMountClassGrids then
        AFMountClassGrids(panel, SetPartyStatus, ForEachPartyTarget, ordersContainer)
    end

    RefreshPartyPanel = function()
        for sel, pill in pairs(rolePills) do
            if sel == M.partySelector then pill:LockHighlight() else pill:UnlockHighlight() end
        end
        for _, td in ipairs(toggleDefs) do
            local tb = toggleBtns[td.key]
            local on = M.partyToggles[td.key] and true or false
            if tb then
                tb:SetText(td.label .. (on and ": ON" or ": OFF"))
                if on then tb:LockHighlight() else tb:UnlockHighlight() end
            end
        end
        for fm, fb in pairs(formBtns) do
            if fm == M.partyFormation then fb:LockHighlight() else fb:UnlockHighlight() end
        end
        for stName, sb in pairs(stanceBtns) do
            if stName == M.partyStance then sb:LockHighlight() else sb:UnlockHighlight() end
        end
    end
end

local function InitMasterTabs()
    -- Shared background for the master tabs.
    local contentBg = getglobal("AzerothFriendMasterContentBg")
    if not contentBg then
        contentBg = CreateFrame("Frame", "AzerothFriendMasterContentBg", AzerothFriendMasterFrame)
        contentBg:SetPoint("TOPLEFT", 294, -134)
        contentBg:SetPoint("BOTTOMRIGHT", -24, 42)
        contentBg:SetFrameLevel(math.max(1, AzerothFriendMasterFrame:GetFrameLevel()))
        if AzerothFriendMasterScrollFrame then
            AzerothFriendMasterScrollFrame:SetFrameLevel(contentBg:GetFrameLevel() + 2)
            if AF_EnableMouseWheelScroll then
                AF_EnableMouseWheelScroll(AzerothFriendMasterScrollFrame)
            end
        end
        SlatePanelBackdrop(contentBg, C_THEME.content, C_THEME.contentAlpha, C_THEME.line, C_THEME.lineAlpha)
    end
    if AzerothFriendApiPanel then
        AzerothFriendApiPanel:ClearAllPoints()
        AzerothFriendApiPanel:SetPoint("TOPLEFT", contentBg, "TOPLEFT", 6, -20)
        AzerothFriendApiPanel:SetPoint("BOTTOMRIGHT", contentBg, "BOTTOMRIGHT", -4, 2)
        AzerothFriendApiPanel:SetFrameLevel(contentBg:GetFrameLevel() + 2)
    end

    -- Tab buttons (10 tabs)
    for i = 1, 10 do
        local tabIndex = i
        local btn = getglobal("AzerothFriendMasterTab" .. tabIndex)
        if btn then
            btn:SetScript("OnClick", function()
                GetSettings().activeTab = tabIndex
                if AzerothFriendMasterScrollFrame then
                    AzerothFriendMasterScrollFrame:SetVerticalScroll(0)
                end
                if tabIndex == 5 and AzerothFriendApiContractScroll then
                    AzerothFriendApiContractScroll:SetVerticalScroll(0)
                    if not BotCache.apiCatalogLoaded then RequestBotApiCatalog() end
                end
                local pageKey = M.pages[tabIndex]
                if pageKey and M.selected then
                    AF_SendMonitorAddon("PAGE\t" .. M.selected .. "\t" .. pageKey)
                end
                RefreshMasterTab()
            end)
        end
    end
end

local function InitMasterControlButtons()
    -- Bottom Remote Control Buttons & Switches (Zero Tokens)
    if AzerothFriendBtnControl then
        AzerothFriendBtnControl:SetScript("OnClick", function()
            local selected = SelectedBot()
            if not selected then return end
            local automatic = IsCompanionFullAutomation()
            local nextMode = automatic and "manual" or "automatic"
            BotCache.controlPending = nextMode
            SendChatMessage(".af control " .. selected.name .. " " .. nextMode)
            UpdateBotCard()
        end)
        Tooltip(AzerothFriendBtnControl, "Companion control",
            "Full Automation handles routine behavior and your goal. Manual Control pauses automation and accepts direct orders. (Zero LLM tokens in manual mode.)")
    end

    -- Thinking Bracket Switch (Zero Tokens)
    if AzerothFriendBtnThinking then
        AzerothFriendBtnThinking:SetScript("OnClick", function()
            local current = NormalizeThinkingBracket(BotCache.thinkingCadence)
            local nextTier = "medium"
            if current == "low" then
                nextTier = "medium"
            elseif current == "medium" then
                nextTier = "high"
            else
                nextTier = "low"
            end
            BotCache.thinkingCadence = nextTier
            UpdateThinkingButton()
            SendChatMessage(".azerothfriend cadence " .. nextTier)
            RefreshMasterTab()
        end)
        AzerothFriendBtnThinking:SetScript("OnEnter", function()
            local self = this or AzerothFriendBtnThinking
            if not self or not GameTooltip then return end
            GameTooltip:SetOwner(self, "ANCHOR_TOP")
            GameTooltip:AddLine("Thinking Bracket (Low / Medium / High)", 1, 0.82, 0)
            GameTooltip:AddLine("Click: Cycle Low -> Medium (Default) -> High", 1, 1, 1)
            local current = NormalizeThinkingBracket(BotCache.thinkingCadence)
            local desc = "Medium (Default): normal speed, 10s cadence, 20s plan, 650 tok, 4 steps"
            if current == "low" then
                desc = "Low: token-saver / light, 24s cadence, 45s plan, 320 tok, 2 steps"
            elseif current == "high" then
                desc = "High: deep thoughts / rich tokens, 4s cadence, 8s plan, 1200 tok, 5 steps"
            end
            GameTooltip:AddLine("Active: " .. desc, 0.7, 0.9, 1)
            GameTooltip:AddLine("Controls thinking speed, token budget, plan depth, and background barriers.", 0.7, 0.7, 0.7)
            GameTooltip:Show()
        end)
        AzerothFriendBtnThinking:SetScript("OnLeave", function() HideOwnedTooltip(this or AzerothFriendBtnThinking) end)
        UpdateThinkingButton()
    end

    if not modeStatusText and AzerothFriendMasterFrame then
        local statusPanel = CreateFrame("Frame", "AzerothFriendModeStatusPanel", AzerothFriendMasterFrame)
        statusPanel:SetPoint("TOPLEFT", 294, -71)
        statusPanel:SetPoint("TOPRIGHT", -286, -71)
        statusPanel:SetHeight(22)
        SlatePanelBackdrop(statusPanel, C_THEME.side, 0.56, C_THEME.line, C_THEME.lineAlpha)
        modeStatusPanel = statusPanel
        modeStatusText = AzerothFriendMasterFrame:CreateFontString("AzerothFriendModeStatusText", "OVERLAY", "GameFontHighlightSmall")
        modeStatusText:SetPoint("TOPLEFT", statusPanel, "TOPLEFT", 7, -4)
        modeStatusText:SetPoint("TOPRIGHT", statusPanel, "TOPRIGHT", -7, -4)
        modeStatusText:SetHeight(16)
        modeStatusText:SetJustifyH("LEFT")
        modeStatusText:SetText(FormatModeStatusSummary())
    end

    if AzerothFriendBtnFollow then
        AzerothFriendBtnFollow:SetScript("OnClick", function()
            SendChatMessage(".af action follow")
            SendChatMessage("follow", "WHISPER", nil, BotCache.name)
            print(COLORS.SUCCESS .. "AzerothFriend: Follow command sent to " .. BotCache.name .. "." .. COLORS.RESET)
        end)
    end

    if AzerothFriendBtnHold then
        AzerothFriendBtnHold:SetScript("OnClick", function()
            SendChatMessage(".af action stop")
            SendChatMessage("stay", "WHISPER", nil, BotCache.name)
            print(COLORS.WARNING .. "AzerothFriend: Hold position command sent to " .. BotCache.name .. "." .. COLORS.RESET)
        end)
    end

    if AzerothFriendBtnAttack then
        AzerothFriendBtnAttack:SetScript("OnClick", function()
            SendChatMessage(".af run attack_my_target")
        end)
    end

    if AzerothFriendBtnLoot then
        AzerothFriendBtnLoot:SetScript("OnClick", function()
            SendChatMessage(".af action loot_all")
            SendChatMessage("loot all", "WHISPER", nil, BotCache.name)
            print(COLORS.ORANGE .. "AzerothFriend: Loot all command sent to " .. BotCache.name .. "." .. COLORS.RESET)
        end)
    end

    if AzerothFriendBtnRest then
        AzerothFriendBtnRest:SetScript("OnClick", function()
            SendChatMessage(".af action eat_drink")
            SendChatMessage("drink", "WHISPER", nil, BotCache.name)
            print(COLORS.CYAN .. "AzerothFriend: Rest/eat_drink command sent to " .. BotCache.name .. "." .. COLORS.RESET)
        end)
    end

    if AzerothFriendBtnSync then
        AzerothFriendBtnSync:SetScript("OnClick", function()
            local botName = BotCache.name
            if not botName or botName == "" then
                local targetName = UnitName("target")
                if targetName and UnitIsPlayer("target") and not UnitIsUnit("target", "player") then
                    botName = targetName
                    BotCache.name = targetName
                end
            end
            if botName and botName ~= "" then
                SendChatMessage(".af inspect " .. botName)
            else
                SendChatMessage(".af inspect")
            end
            RequestBotApiCatalog()
            print(COLORS.SUCCESS .. "AzerothFriend: Zero-token context & catalog sync requested for " .. (botName or "companion") .. "." .. COLORS.RESET)
        end)
    end
end

local function InitMasterFooter()
    -- Footer: camera status, whisper box, auto-refresh and plain text toggles
    local footer = getglobal("AzerothFriendFooter")
    if not footer then
        footer = CreateFrame("Frame", "AzerothFriendFooter", AzerothFriendMasterFrame)
        footer:SetPoint("BOTTOMLEFT", 296, 6)
        footer:SetPoint("BOTTOMRIGHT", -24, 6)
        footer:SetHeight(30)

        cameraDot = footer:CreateTexture(nil, "ARTWORK")
        AF_SetSize(cameraDot, 8, 8)
        cameraDot:SetPoint("LEFT", 2, 0)
        cameraDot:SetTexture("Interface\\Buttons\\WHITE8X8")

        cameraText = footer:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        cameraText:SetPoint("LEFT", cameraDot, "RIGHT", 6, 0)
        cameraText:SetWidth(150)
        cameraText:SetHeight(12)
        cameraText:SetJustifyH("LEFT")

        sayBox = CreateFrame("EditBox", "AzerothFriendWhisperEdit", footer, "InputBoxTemplate")
        sayBox:SetHeight(22)
        sayBox:SetPoint("RIGHT", footer, "RIGHT", -220, 0)
        sayBox:SetWidth(120)
        sayBox:SetAutoFocus(false)
    AF_TrackFocus(sayBox)
        sayBox:SetScript("OnEscapePressed", function()
        local self = this self:ClearFocus() end)
        Placeholder(sayBox, "Whisper bot")

        local function DoWhisper()
            local b = SelectedBot()
            local msg = Trim(sayBox:GetText())
            if b and b.name and msg ~= "" then
                if AF_Match(msg, "^%.af ") or AF_Match(msg, "^%.azerothfriend ") then
                    SendChatMessage(msg)
                elseif NativeSendChatMessage then
                    NativeSendChatMessage(msg, "WHISPER", nil, b.name)
                end
                sayBox:SetText("")
                sayBox:ClearFocus()
            end
        end
        sayBox:SetScript("OnEnterPressed", function()
        local self = this DoWhisper() end)

        sendButton = CreateFrame("Button", nil, footer, "UIPanelButtonTemplate")
        AF_SetSize(sendButton, 62, 22)
        sendButton:SetPoint("LEFT", sayBox, "RIGHT", 4, 0)
        sendButton:SetText("Whisper")
        sendButton:SetScript("OnClick", DoWhisper)

        autoCheck = CreateFrame("CheckButton", "AzerothFriendAutoCheck", footer, "UICheckButtonTemplate")
        AF_SetSize(autoCheck, 20, 20)
        autoCheck:SetPoint("LEFT", sendButton, "RIGHT", 8, 0)
        getglobal("AzerothFriendAutoCheckText"):SetText("Auto")
        getglobal("AzerothFriendAutoCheckText"):SetFontObject(GameFontHighlightSmall)
        autoCheck:SetChecked(1)
        Tooltip(autoCheck, "Auto-refresh HUD", "Refreshes the companion roster and displayed telemetry automatically.")
        autoCheck:SetScript("OnClick", function()
        local self = this or autoCheck
            M.autoRefresh = self:GetChecked() and true or false
            if M.autoRefresh then
                M.listAt = 0
                M.pageAt = 0
                if RefreshMasterTab then RefreshMasterTab() end
            end
        end)

        plainCheck = CreateFrame("CheckButton", "AzerothFriendPlainCheck", footer, "UICheckButtonTemplate")
        AF_SetSize(plainCheck, 20, 20)
        plainCheck:SetPoint("LEFT", autoCheck, "RIGHT", 40, 0)
        getglobal("AzerothFriendPlainCheckText"):SetText("Plain")
        getglobal("AzerothFriendPlainCheckText"):SetFontObject(GameFontHighlightSmall)
        plainCheck:SetChecked(nil)
        Tooltip(plainCheck, "Plain telemetry", "Displays server telemetry as plain text without color formatting.")
        plainCheck:SetScript("OnClick", function()
        local self = this or plainCheck
            M.plain = self:GetChecked() and true or false
            if M.pageLinesByPage and M.pageData then
                for pageKey, lines in pairs(M.pageLinesByPage) do
                    M.pageData[pageKey] = FormatServerPageText(lines)
                end
            end
            if RefreshMasterTab then RefreshMasterTab() end
        end)

        updatedText = footer:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
        updatedText:SetPoint("LEFT", cameraText, "RIGHT", 10, 0)
        updatedText:SetPoint("RIGHT", sayBox, "LEFT", -8, 0)
        updatedText:SetHeight(12)
        updatedText:SetJustifyH("LEFT")
    end
end

ApplyMasterLayout = function()
    if not AzerothFriendMasterFrame then return end
    local s = GetSettings()
    local hidden = s.sidebarHidden and true or false
    local sideW = SIDEBAR_WIDTH_DEFAULT
    local rightX = hidden and (12 + 28 + 8) or (12 + sideW + 12)
    local rosterDelta = (12 + sideW + 12) - (12 + 28 + 8)
    local minFrameW = hidden and (540 - rosterDelta) or 540
    if AzerothFriendMasterFrame.SetMinResize then
        AzerothFriendMasterFrame:SetMinResize(minFrameW, 380)
    end

    local prevHidden = AzerothFriendMasterFrame.afSidebarHidden
    AzerothFriendMasterFrame.afSidebarHidden = hidden
    if prevHidden ~= nil and prevHidden ~= hidden then
        local curW = AzerothFriendMasterFrame:GetWidth() or 980
        local delta = hidden and -rosterDelta or rosterDelta
        local newW = math.max(minFrameW, curW + delta)
        local actualDelta = newW - curW
        if actualDelta ~= 0 then
            local point, relTo, relPoint, x, y = AzerothFriendMasterFrame:GetPoint(1)
            AzerothFriendMasterFrame:SetWidth(newW)
            if point and x and y then
                local xShift = 0
                if string.find(point, "LEFT") then
                    xShift = -actualDelta
                elseif not string.find(point, "RIGHT") then
                    xShift = -actualDelta / 2
                end
                if xShift ~= 0 then
                    AzerothFriendMasterFrame:ClearAllPoints()
                    AzerothFriendMasterFrame:SetPoint(point, relTo or UIParent, relPoint or point, x + xShift, y)
                end
            end
            SaveFramePosition(AzerothFriendMasterFrame)
        end
    end

    local frameW = AzerothFriendMasterFrame:GetWidth() or 980
    if frameW < minFrameW then frameW = minFrameW end
    local rightW = math.max(260, frameW - rightX - 24)

    local side = getglobal("AzerothFriendSidebar")
    if side then
        if hidden then
            side:Hide()
            if sidebarToggleBtn then
                sidebarToggleBtn:ClearAllPoints()
                sidebarToggleBtn:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", 12, -36)
                sidebarToggleBtn:SetText(">>")
            end
        else
            side:Show()
            side:SetWidth(sideW)
            if sidebarToggleBtn then
                sidebarToggleBtn:ClearAllPoints()
                sidebarToggleBtn:SetPoint("TOPRIGHT", side, "TOPRIGHT", -8, -6)
                sidebarToggleBtn:SetText("<<")
            end
        end
        local chipW = math.floor((sideW - 20 - 3 * 4) / 4)
        for i, c in ipairs(chips) do
            c:SetWidth(chipW)
        end
        local btnNames = { "AzerothFriendTelemetryInspect", "AzerothFriendTelemetryGoals", "AzerothFriendTelemetrySettings" }
        local btnW = math.floor((sideW - 16 - 2 * 4) / 3)
        for i, bname in ipairs(btnNames) do
            local b = getglobal(bname)
            if b then
                b:SetWidth(btnW)
                b:ClearAllPoints()
                b:SetPoint("BOTTOMLEFT", side, "BOTTOMLEFT", 8 + (i - 1) * (btnW + 4), 23)
            end
        end
    end

    local card = getglobal("AzerothFriendSelectedBotCard")
    if card then
        card:ClearAllPoints()
        card:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", rightX, -32)
        card:SetPoint("TOPRIGHT", AzerothFriendMasterFrame, "TOPRIGHT", -24, -32)
    end

    if modeStatusPanel then
        modeStatusPanel:ClearAllPoints()
        modeStatusPanel:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", rightX - 2, -71)
        if AzerothFriendBtnThinking then
            modeStatusPanel:SetPoint("RIGHT", AzerothFriendBtnThinking, "LEFT", -6, 0)
        else
            modeStatusPanel:SetPoint("TOPRIGHT", AzerothFriendMasterFrame, "TOPRIGHT", -286, -71)
        end
    end

    local row2Btns = { followButton, gotoButton, replanButton, statusButton, AzerothFriendBtnSync }
    local r2X = 0
    local r2Row = 0
    for _, rb in ipairs(row2Btns) do
        if rb then
            local rw = rb:GetWidth() or 76
            if r2X > 0 and (r2X + rw) > rightW then
                r2X = 0
                r2Row = r2Row + 1
            end
            rb:ClearAllPoints()
            rb:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", rightX + r2X, -98 - r2Row * 24)
            r2X = r2X + rw + 4
        end
    end

    local tabBaseY = -128 - r2Row * 24
    local tabIds = { 1, 3, 8, 5 }
    local curX = 0
    local curRow = 0
    for _, tid in ipairs(tabIds) do
        local btn = getglobal("AzerothFriendMasterTab" .. tid)
        if btn then
            local bw = btn:GetWidth() or 64
            if curX > 0 and (curX + bw) > rightW then
                curX = 0
                curRow = curRow + 1
            end
            btn:ClearAllPoints()
            btn:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", rightX + curX, tabBaseY - curRow * 24)
            curX = curX + bw + 2
        end
    end

    local totalRows = r2Row + curRow
    local bgTop = -134 - totalRows * 24
    local contentTop = -154 - totalRows * 24
    local contentBg = getglobal("AzerothFriendMasterContentBg")
    if contentBg then
        contentBg:ClearAllPoints()
        contentBg:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", rightX - 2, bgTop)
        contentBg:SetPoint("BOTTOMRIGHT", AzerothFriendMasterFrame, "BOTTOMRIGHT", -24, 42)
    end
    if AzerothFriendMasterScrollFrame then
        AzerothFriendMasterScrollFrame:ClearAllPoints()
        AzerothFriendMasterScrollFrame:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", rightX, contentTop)
        AzerothFriendMasterScrollFrame:SetPoint("BOTTOMRIGHT", AzerothFriendMasterFrame, "BOTTOMRIGHT", -26, 44)
    end
    if AzerothFriendPartyPanel then
        AzerothFriendPartyPanel:ClearAllPoints()
        AzerothFriendPartyPanel:SetPoint("TOPLEFT", AzerothFriendMasterFrame, "TOPLEFT", rightX, contentTop)
        AzerothFriendPartyPanel:SetPoint("BOTTOMRIGHT", AzerothFriendMasterFrame, "BOTTOMRIGHT", -24, 44)
    end

    local footer = getglobal("AzerothFriendFooter")
    if footer then
        footer:ClearAllPoints()
        footer:SetPoint("BOTTOMLEFT", AzerothFriendMasterFrame, "BOTTOMLEFT", rightX, 6)
        footer:SetPoint("BOTTOMRIGHT", AzerothFriendMasterFrame, "BOTTOMRIGHT", -24, 6)
    end
end

local function ApplyMasterScale(val)
    local s = GetSettings()
    local sc = tonumber(val) or tonumber(s.uiScale) or 1.0
    if sc > 2.0 then sc = sc / 100.0 end
    sc = math.floor(sc * 20 + 0.5) / 20
    if sc < 0.65 then sc = 0.65 end
    if sc > 1.35 then sc = 1.35 end
    s.uiScale = sc
    if AzerothFriendMasterFrame and AzerothFriendMasterFrame.SetScale then
        AzerothFriendMasterFrame:SetScale(sc)
    end
    local resetBtn = getglobal("AzerothFriendScaleResetBtn")
    if resetBtn then
        resetBtn:SetText(string.format("%d%%", math.floor(sc * 100 + 0.5)))
    end
    if ApplyMasterLayout then ApplyMasterLayout() end
    return sc
end

local function InitMasterScaleControls(titleBar, anchorFrame)
    if not titleBar or getglobal("AzerothFriendScalePlusBtn") then return end
    local plusBtn = CreateFrame("Button", "AzerothFriendScalePlusBtn", titleBar, "UIPanelButtonTemplate")
    AF_SetSize(plusBtn, 20, 18)
    if anchorFrame then
        plusBtn:SetPoint("RIGHT", anchorFrame, "LEFT", -10, 0)
    else
        plusBtn:SetPoint("RIGHT", titleBar, "RIGHT", -36, 0)
    end
    plusBtn:SetText("+")
    plusBtn:SetScript("OnClick", function()
        local cur = tonumber(GetSettings().uiScale) or 1.0
        ApplyMasterScale(cur + 0.05)
    end)

    local resetBtn = CreateFrame("Button", "AzerothFriendScaleResetBtn", titleBar, "UIPanelButtonTemplate")
    AF_SetSize(resetBtn, 44, 18)
    resetBtn:SetPoint("RIGHT", plusBtn, "LEFT", -2, 0)
    resetBtn:SetText("100%")
    resetBtn:SetScript("OnClick", function()
        ApplyMasterScale(1.0)
    end)

    local minusBtn = CreateFrame("Button", "AzerothFriendScaleMinusBtn", titleBar, "UIPanelButtonTemplate")
    AF_SetSize(minusBtn, 20, 18)
    minusBtn:SetPoint("RIGHT", resetBtn, "LEFT", -2, 0)
    minusBtn:SetText("-")
    minusBtn:SetScript("OnClick", function()
        local cur = tonumber(GetSettings().uiScale) or 1.0
        ApplyMasterScale(cur - 0.05)
    end)

    Tooltip(resetBtn, "Addon UI Scale", "Adjusts AzerothFriend HUD scale (65% to 135%) and reflows panels to prevent overlap. Click % to reset.")
end

local function InitializeMasterFrame()
    SetupFrame(AzerothFriendMasterFrame, AzerothFriendMasterFrameTitleBar, 540, 380)
    if type(UISpecialFrames) == "table" then table.insert(UISpecialFrames, "AzerothFriendMasterFrame") end
    if AzerothFriendMasterFrame:GetWidth() < 540 then
        AzerothFriendMasterFrame:SetWidth(980)
    end
    if AzerothFriendMasterFrame:GetHeight() < 380 then
        AzerothFriendMasterFrame:SetHeight(620)
    end

    -- Server Autopilot Status Pill in Title Bar
    if not serverPill and AzerothFriendMasterFrameTitleBar then
        serverPill = CreateFrame("Frame", nil, AzerothFriendMasterFrameTitleBar)
        serverPill:SetHeight(18)
        serverPill:SetPoint("RIGHT", AzerothFriendMasterFrameTitleBar, "RIGHT", -36, 0)
        serverPillText = serverPill:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        serverPillText:SetPoint("CENTER", serverPill, "CENTER", 0, 0)
        UpdateServerState()
        InitMasterScaleControls(AzerothFriendMasterFrameTitleBar, serverPill)
    end
    ApplyMasterScale(GetSettings().uiScale or 1.0)

    if AFFavorites and AFFavorites.Init then
        AFFavorites.Init({
            GetSettings = GetSettings,
            GetBotCache = function() return BotCache end,
            SendAction = function(action, params)
                local cmd = ".af action " .. tostring(action or "")
                if params and params ~= "" then
                    cmd = cmd .. " " .. tostring(params)
                end
                SendChatMessage(cmd)
                print(COLORS.SUCCESS .. "AzerothFriend: " .. COLORS.RESET .. "Dispatched favorite: " .. tostring(action) ..
                      ((params and params ~= "") and (" " .. tostring(params)) or ""))
            end,
            RequestRefresh = RefreshMasterTab,
            COLORS = COLORS,
            Print = print,
            Tooltip = Tooltip,
            HideTooltip = HideOwnedTooltip,
        })
    end

    InitMasterSidebar()
    InitMasterBotCard()
    InitMasterActionButtons()
    InitMasterApiPanel()
    InitMasterTabs()
    InitMasterControlButtons()
    InitMasterFooter()
    AzerothFriendMasterFrame.afSidebarHidden = GetSettings().sidebarHidden and true or false
    ApplyMasterLayout()

    AF_HookScript(AzerothFriendMasterFrame, "OnSizeChanged", function()
        if ApplyMasterLayout then ApplyMasterLayout() end
        if RefreshMasterTab then RefreshMasterTab() end
    end)

    if UpdateBotCard then UpdateBotCard() end
    if UpdateFooterCamera then UpdateFooterCamera() end
    if UpdateServerState then UpdateServerState() end
    if RefreshRosterList then RefreshRosterList() end

    AF_HookScript(AzerothFriendMasterFrame, "OnShow", function()
        M.helloAt = GetTime()
        AF_SendMonitorAddon("HELLO", true)
        M.listAt = 0
        if (not M.selected or M.selected == "") and BotCache.guid then
            SelectBot(BotCache.guid)
        end
        if autoCheck then autoCheck:SetChecked((M.autoRefresh ~= false) and 1 or nil) end
        if plainCheck then plainCheck:SetChecked(M.plain and 1 or nil) end
        if UpdateBotCard then UpdateBotCard() end
        if UpdateFooterCamera then UpdateFooterCamera() end
        if RefreshRosterList then RefreshRosterList() end
        RefreshMasterTab()
    end)

    local s = GetSettings()
    if s.showMaster then
        AzerothFriendMasterFrame:Show()
        RefreshMasterTab()
    else
        AzerothFriendMasterFrame:Hide()
    end
end

-- Initialize all components
AzerothFriendBackend = {
    GetMonitor = function() return M end,
    GetBotCache = function() return BotCache end,
}

local function InitializeUI()
    local settings = GetSettings()

    SetupMinimapButton()

    -- Floating panels
    SetupFrame(AzerothFriendStateFrame, AzerothFriendStateFrameTitleBar, 260, 140)
    SetupFrame(AzerothFriendThoughtFrame, AzerothFriendThoughtFrameTitleBar, 260, 120)
    SetupFrame(AzerothFriendActionFrame, AzerothFriendActionFrameTitleBar, 260, 100)
    SetupFrame(AzerothFriendEnvFrame, AzerothFriendEnvFrameTitleBar, 260, 120)
    SetupFrame(AzerothFriendMemoryFrame, AzerothFriendMemoryFrameTitleBar, 260, 140)

    if AF_EnableMouseWheelScroll then
        AF_EnableMouseWheelScroll(AzerothFriendStateScrollFrame)
        AF_EnableMouseWheelScroll(AzerothFriendThoughtScrollFrame)
        AF_EnableMouseWheelScroll(AzerothFriendActionScrollFrame)
        AF_EnableMouseWheelScroll(AzerothFriendEnvScrollFrame)
        AF_EnableMouseWheelScroll(AzerothFriendMemoryScrollFrame)
    end

    -- Master HUD
    InitializeMasterFrame()
    HookAllChatFrames()

    if settings.layoutMode == "floating" then
        ApplyLayoutMode()
    end
end

-- ----------------------------------------------------------------------------
-- Event Listener Frame
-- ----------------------------------------------------------------------------

local listener = CreateFrame("Frame", "AzerothFriendEventListener")
listener:RegisterEvent("ADDON_LOADED")
listener:RegisterEvent("PLAYER_ENTERING_WORLD")
listener:RegisterEvent("PARTY_MEMBERS_CHANGED")
listener:RegisterEvent("RAID_ROSTER_UPDATE")
listener:RegisterEvent("PLAYER_TARGET_CHANGED")
listener:RegisterEvent("CHAT_MSG_SYSTEM")
listener:RegisterEvent("CHAT_MSG_ADDON")
listener:RegisterEvent("CHAT_MSG_WHISPER")
listener:RegisterEvent("CHAT_MSG_WHISPER_INFORM")
listener:RegisterEvent("CHAT_MSG_SAY")
listener:RegisterEvent("CHAT_MSG_YELL")
listener:RegisterEvent("CHAT_MSG_PARTY")
listener:RegisterEvent("CHAT_MSG_PARTY_LEADER")
listener:RegisterEvent("CHAT_MSG_EMOTE")
listener:RegisterEvent("CHAT_MSG_TEXT_EMOTE")
listener:RegisterEvent("CHAT_MSG_MONSTER_SAY")
listener:RegisterEvent("CHAT_MSG_MONSTER_YELL")
listener:RegisterEvent("CHAT_MSG_MONSTER_EMOTE")

listener:SetScript("OnEvent", function(s, ev, p1, p2, p3, p4)
    local evt = event or ev
    local a1 = (arg1 ~= nil) and arg1 or p1
    local a2 = (arg2 ~= nil) and arg2 or p2
    local a3 = (arg3 ~= nil) and arg3 or p3
    local a4 = (arg4 ~= nil) and arg4 or p4
    if evt == "ADDON_LOADED" then
        local loadedAddon = a1
        if loadedAddon == ADDON_NAME then
            InitializeUI()
            HookAllChatFrames()
        end
    elseif evt == "PLAYER_ENTERING_WORLD" then
        HookAllChatFrames()
        if not ChatFrame_OnEvent_AFOrig and ChatFrame_OnEvent then
            ChatFrame_OnEvent_AFOrig = ChatFrame_OnEvent
            ChatFrame_OnEvent = function(evArg)
                local e = evArg or event
                if AF_ShouldFilterChat(e, arg1, arg2) then
                    return
                end
                return ChatFrame_OnEvent_AFOrig(evArg)
            end
        end
        if not BotCache or (BotCache.name or "") == "" then
            AF_SendMonitorAddon("HELLO", true)
        end
    elseif evt == "PARTY_MEMBERS_CHANGED" or evt == "RAID_ROSTER_UPDATE" then
        M.listAt = 0
    elseif evt == "PLAYER_TARGET_CHANGED" then
        if UpdateBotCard then UpdateBotCard() end
    elseif evt == "CHAT_MSG_SYSTEM" then
        local message = a1
        ProcessMessage(message)
    elseif evt == "CHAT_MSG_ADDON" then
        local prefix, payload, channel, sender = a1, a2, a3, a4
        if (prefix == "AFUI" or prefix == "OAPM") and type(payload) == "string" then
            if OnMonitorMessage then OnMonitorMessage(payload) end
            return
        end
        if prefix == ADDON_PREFIX and type(payload) == "string" then
            ProcessMessage(payload)
        end
        return
    elseif evt and string.find(evt, "^CHAT_MSG_") and evt ~= "CHAT_MSG_SYSTEM" then
        local msg, sender = a1, a2
        local chan = "say"
        if evt == "CHAT_MSG_PARTY" or evt == "CHAT_MSG_PARTY_LEADER" then
            chan = "party"
        elseif evt == "CHAT_MSG_WHISPER" or evt == "CHAT_MSG_WHISPER_INFORM" then
            chan = "whisper"
        elseif evt == "CHAT_MSG_YELL" then
            chan = "yell"
        elseif evt == "CHAT_MSG_MONSTER_SAY" then
            chan = "npc-say"
        elseif evt == "CHAT_MSG_MONSTER_YELL" then
            chan = "npc-yell"
        elseif evt == "CHAT_MSG_MONSTER_EMOTE" or evt == "CHAT_MSG_EMOTE" or evt == "CHAT_MSG_TEXT_EMOTE" then
            chan = "emote"
        end
        RecordChat(sender, chan, msg)
    end
end)

-- Repaint queued telemetry every 0.2s and age the rolling token window.
listener:SetScript("OnUpdate", function(s, p1)
    local elapsed = arg1 or p1 or 0
    local now = GetTime()
    local oldestCall = BotCache.callTimestamps[1]
    if oldestCall and now - oldestCall.time >= 60 then
        UpdateTokenVelocity(now)
        RequestRefresh()
    end
    if refreshQueued then
        refreshElapsed = refreshElapsed + elapsed
        if refreshElapsed >= 0.2 then
            refreshElapsed = 0
            refreshQueued = false
            RefreshMasterTab()
        end
    end

    local masterShown = AzerothFriendMasterFrame and AzerothFriendMasterFrame:IsShown()
    if masterShown then
        if not M.allowed then
            if not M.denied and (now - M.helloAt >= 6) then
                M.helloAt = now
                AF_SendMonitorAddon("HELLO")
            end
        else
            if (M.autoRefresh ~= false) and (now - M.listAt >= 5) then
                M.listAt = now
                AF_SendMonitorAddon("LIST", true)
            end

            local s = GetSettings()
            local pageKey = M.pages[s.activeTab]
            if pageKey and tonumber(M.selected) and (M.autoRefresh ~= false) then
                local every = 3
                if s.activeTab == 1 then every = 1.5
                elseif s.activeTab == 8 then every = 10
                elseif s.activeTab == 9 then every = 3
                end
                if (not M.waiting and (now - M.pageAt >= every)) or (M.waiting and (now - M.askedAt >= 10)) then
                    M.waiting = true
                    M.askedAt = now
                    AF_SendMonitorAddon("PAGE\t" .. M.selected .. "\t" .. pageKey, true)
                end
            end
        end
    end
end)

-- ----------------------------------------------------------------------------
-- Slash Commands
-- ----------------------------------------------------------------------------

function AFShowMonitorOverview()
    local settings = GetSettings()
    if AzerothFriendMasterFrame:IsShown() and settings.activeTab == 1 then
        AzerothFriendMasterFrame:Hide()
    else
        settings.activeTab = 1
        AzerothFriendMasterFrame:Show()
        RefreshMasterTab()
    end
end

SLASH_AZEROTHFRIEND_MONITOR1 = "/afm"
SLASH_AZEROTHFRIEND_MONITOR2 = "/afmonitor"
SLASH_AZEROTHFRIEND_MONITOR3 = "/oapm"
SLASH_AZEROTHFRIEND_MONITOR4 = "/om"
SlashCmdList["AZEROTHFRIEND_MONITOR"] = function()
    if AzerothFriendMasterFrame then
        if AzerothFriendMasterFrame:IsShown() then
            AzerothFriendMasterFrame:Hide()
        else
            AzerothFriendMasterFrame:Show()
            if RefreshMasterTab then RefreshMasterTab() end
        end
    end
end

local function HandleFeedbackCommand(rawRest)
    local maxLen = 240
    local maxEntries = 50
    local rest = Trim(string.gsub(rawRest or "", "[\r\n]+", " "))
    local lowerRest = string.lower(rest)

    if rest == "" or lowerRest == "help" or lowerRest == "?" then
        print(COLORS.HEADER .. "=== AzerothFriend Feedback ===" .. COLORS.RESET)
        print(COLORS.SUBHEADER .. "/af feedback <note>" .. COLORS.RESET .. " - Save a local feedback note (max " .. maxLen .. " chars, keeps last " .. maxEntries .. ")")
        print(COLORS.SUBHEADER .. "/af feedback log" .. COLORS.RESET .. " - List recent saved feedback entries for this character")
        print(COLORS.SUBHEADER .. "/af feedback help" .. COLORS.RESET .. " - Show this feedback help")
        return
    end

    local s = GetSettings()
    if type(s.feedbackLog) ~= "table" then
        s.feedbackLog = {}
    end
    local log = s.feedbackLog
    local playerName = (UnitName and UnitName("player")) or "Default"

    if lowerRest == "log" then
        local count = table.getn(log)
        if count == 0 then
            print(COLORS.MUTED .. "AzerothFriend Feedback: No saved entries for " .. playerName .. "." .. COLORS.RESET)
            return
        end
        local showLimit = 10
        local startIdx = count - showLimit + 1
        if startIdx < 1 then startIdx = 1 end
        print(COLORS.HEADER .. "=== AzerothFriend Feedback Log (" .. count .. "/" .. maxEntries .. ", " .. playerName .. ") ===" .. COLORS.RESET)
        for i = startIdx, count do
            local entry = log[i]
            if type(entry) == "table" then
                local ts = entry.timestamp or "?"
                local ctx = type(entry.context) == "table" and entry.context or {}
                local bot = ctx.bot or "None"
                local mode = ctx.mode or "unknown"
                local zone = ctx.zone or "Unknown"
                local noteText = entry.note or ""
                print(COLORS.SUBHEADER .. "[" .. i .. "] " .. COLORS.MUTED .. ts .. COLORS.RESET .. " (" .. bot .. " | " .. mode .. " | " .. zone .. "): " .. COLORS.VALUE .. noteText .. COLORS.RESET)
            end
        end
        return
    end

    local truncated = false
    local note = rest
    if string.len(note) > maxLen then
        note = string.sub(note, 1, maxLen)
        truncated = true
    end

    local ctx = {
        player = playerName,
        zone = (GetZoneText and GetZoneText()) or (BotCache and BotCache.zone) or "Unknown",
        subzone = (GetSubZoneText and GetSubZoneText()) or (BotCache and BotCache.subzone) or "",
        bot = (BotCache and BotCache.name ~= "" and BotCache.name) or "None",
        mode = (BotCache and BotCache.actionMode) or "unknown",
        mindset = (BotCache and BotCache.mindset) or "IDLE",
        activeTab = s.activeTab or 1,
        layoutMode = s.layoutMode or "tabbed",
        hudOpen = (AzerothFriendMasterFrame and AzerothFriendMasterFrame.IsShown and AzerothFriendMasterFrame:IsShown()) and true or false,
    }
    local entry = {
        timestamp = date and date("%Y-%m-%d %H:%M:%S") or "",
        note = note,
        truncated = truncated and true or nil,
        context = ctx,
    }
    table.insert(log, entry)
    while table.getn(log) > maxEntries do
        table.remove(log, 1)
    end
    local idx = table.getn(log)
    local truncTag = truncated and " (truncated to " .. maxLen .. " chars)" or ""
    print(COLORS.SUCCESS .. "AzerothFriend Feedback: " .. COLORS.RESET .. "Saved #" .. idx .. "/" .. maxEntries .. truncTag .. " [" .. ctx.bot .. " | " .. ctx.zone .. "]: " .. note)
end

SLASH_AZEROTHFRIEND1 = "/af"
SLASH_AZEROTHFRIEND2 = "/azerothfriend"
SLASH_AZEROTHFRIEND3 = "/friend"

SlashCmdList["AZEROTHFRIEND"] = function(arg)
    if AFHandleSlash and AFHandleSlash(arg or "") then return end
    local raw = Trim(arg or "")
    local head, tail = AF_Match(raw, "^(%S+)%s*(.*)$")
    if head and string.lower(head) == "feedback" then
        HandleFeedbackCommand(tail or "")
        return
    end
    if head and (string.lower(head) == "fav" or string.lower(head) == "favorites") then
        if AFFavorites and AFFavorites.HandleSlash then
            AFFavorites.HandleSlash(tail or "")
        end
        return
    end
    local cmd = string.lower(raw)
    local s = GetSettings()

    if head and (string.lower(head) == "ai" or string.lower(head) == "aimmo" or string.lower(head) == "brain") then
        if AFShowAiMmo then
            AFShowAiMmo(tail or "")
        end
        return
    end
    if AFShowInspector and (cmd == "gear" or cmd == "bags" or cmd == "diag") then
        AFShowInspector(cmd)
    elseif cmd == "" or cmd == "hud" or cmd == "dashboard" then
        if AzerothFriendMasterFrame:IsShown() then
            AzerothFriendMasterFrame:Hide()
        else
            AzerothFriendMasterFrame:Show()
            RefreshMasterTab()
        end
    elseif cmd == "master" or cmd == "telemetry" or cmd == "details" or cmd == "inspector" then
        if AzerothFriendMasterFrame:IsShown() then
            AzerothFriendMasterFrame:Hide()
        else
            AzerothFriendMasterFrame:Show()
            RefreshMasterTab()
        end
    elseif cmd == "overview" then
        s.activeTab = 1
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:SetVerticalScroll(0) end
        if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        RefreshMasterTab()
    elseif cmd == "context" or cmd == "env" or cmd == "radar" or cmd == "surroundings" then
        s.activeTab = 2
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:SetVerticalScroll(0) end
        if s.layoutMode == "floating" then
            if AzerothFriendStateFrame then AzerothFriendStateFrame:Show() end
            if AzerothFriendEnvFrame then AzerothFriendEnvFrame:Show() end
        else
            if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        end
        RefreshMasterTab()
    elseif cmd == "debug" or cmd == "mindset" then
        s.activeTab = 3
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:SetVerticalScroll(0) end
        if s.layoutMode == "floating" then
            if AzerothFriendMemoryFrame then AzerothFriendMemoryFrame:Show() end
        else
            if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        end
        RefreshMasterTab()
    elseif cmd == "actions" then
        s.activeTab = 4
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:SetVerticalScroll(0) end
        if s.layoutMode == "floating" then
            if AzerothFriendActionFrame then AzerothFriendActionFrame:Show() end
        else
            if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        end
        RefreshMasterTab()
    elseif cmd == "api" or cmd == "botapi" or cmd == "catalog" then
        s.activeTab = 5
        if AzerothFriendApiContractScroll then AzerothFriendApiContractScroll:SetVerticalScroll(0) end
        if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        RequestBotApiCatalog()
        RefreshMasterTab()
    elseif cmd == "thoughts" or cmd == "thought" or cmd == "memory" then
        s.activeTab = 6
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:SetVerticalScroll(0) end
        if s.layoutMode == "floating" then
            if AzerothFriendThoughtFrame then AzerothFriendThoughtFrame:Show() end
        else
            if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        end
        RefreshMasterTab()
    elseif cmd == "party" then
        s.activeTab = 10
        if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        RefreshMasterTab()
    elseif cmd == "travel" or cmd == "errand" then
        s.activeTab = 8
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:SetVerticalScroll(0) end
        if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        RefreshMasterTab()
    elseif cmd == "autopilot" or string.find(cmd, "^autopilot%s+") then
        local apArg = Trim(string.gsub(raw, "^[Aa][Uu][Tt][Oo][Pp][Ii][Ll][Oo][Tt]%s*", ""))
        if apArg == "" then
            s.activeTab = 8
            if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:SetVerticalScroll(0) end
            if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
            RefreshMasterTab()
        elseif BotCache.name and BotCache.name ~= "" then
            SendChatMessage(".af autopilot " .. BotCache.name .. " " .. apArg)
        else
            SendChatMessage(".af autopilot " .. apArg)
        end
    elseif cmd == "planner" or cmd == "plan" then
        s.activeTab = 8
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:SetVerticalScroll(0) end
        if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        RefreshMasterTab()
    elseif cmd == "events" or cmd == "event" or cmd == "results" then
        s.activeTab = 9
        if AzerothFriendMasterScrollFrame then AzerothFriendMasterScrollFrame:SetVerticalScroll(0) end
        if AzerothFriendMasterFrame then AzerothFriendMasterFrame:Show() end
        RefreshMasterTab()
    elseif cmd == "monitor" or cmd == "m" then
        if ToggleAzerothFriendMonitor then ToggleAzerothFriendMonitor() end
    elseif cmd == "minimap" then
        s.showMinimap = not s.showMinimap
        if AzerothFriendMinimapButton then
            if s.showMinimap then AzerothFriendMinimapButton:Show() else AzerothFriendMinimapButton:Hide() end
        end
        print(COLORS.HEADER .. "AzerothFriend UI: " .. COLORS.RESET .. "Minimap button " .. (s.showMinimap and COLORS.SUCCESS .. "enabled" or COLORS.MUTED .. "disabled") .. COLORS.RESET)
    elseif string.find(cmd, "^suggest") or string.find(cmd, "^generate") then
        local scope = string.gsub(string.gsub(cmd, "^suggest%s*", ""), "^generate%s*", "")
        if scope == "" then scope = "both" end
        AFRequestSuggestions(scope)
    elseif string.find(cmd, "^run%s*") then
        local runArg = Trim(string.gsub(raw, "^[Rr][Uu][Nn]%s*", ""))
        if runArg == "" or string.lower(runArg) == "help" or runArg == "?" then
            SendChatMessage(".af run help")
            print(COLORS.HEADER .. "Usage: /af run <action|@role> [args] (e.g. /af run follow, /af run @tank pull)" .. COLORS.RESET)
        else
            SendChatMessage(".af run " .. runArg)
            print(COLORS.SUCCESS .. "AzerothFriend: Sent typed run '" .. runArg .. "'." .. COLORS.RESET)
        end
    elseif string.find(cmd, "^order%s*") then
        local orderArg = Trim(string.gsub(raw, "^[Oo][Rr][Dd][Ee][Rr]%s*", ""))
        if orderArg == "" or string.lower(orderArg) == "help" or orderArg == "?" then
            print(COLORS.HEADER .. "Usage: /af order <@all|@tank|@heal|@dps|@melee|@ranged> <action> [args]" .. COLORS.RESET)
        else
            SendChatMessage(".af order " .. orderArg)
            print(COLORS.SUCCESS .. "AzerothFriend: Sent role order '" .. orderArg .. "'." .. COLORS.RESET)
        end
    elseif string.find(cmd, "^cancel%s*") then
        local cancelArg = Trim(string.gsub(raw, "^[Cc][Aa][Nn][Cc][Ee][Ll]%s*", ""))
        local first = AF_Match(cancelArg, "^(%S+)")
        if first and (string.sub(first, 1, 1) == "@" or (BotCache.name and string.lower(first) == string.lower(BotCache.name))) then
            SendChatMessage(".af cancel " .. cancelArg)
        elseif BotCache.name and BotCache.name ~= "" then
            SendChatMessage(".af cancel " .. BotCache.name .. (cancelArg ~= "" and (" " .. cancelArg) or ""))
        else
            print(COLORS.HEADER .. "Usage: /af cancel <botName|@role> [all|queue|plan|fishing|errands|hunt]" .. COLORS.RESET)
        end
    elseif cmd == "ready" or string.find(cmd, "^ready%s+") or cmd == "party_ready" or string.find(cmd, "^party_ready%s+") then
        local readyArg = Trim(string.gsub(string.gsub(raw, "^[Pp][Aa][Rr][Tt][Yy]_[Rr][Ee][Aa][Dd][Yy]%s*", ""), "^[Rr][Ee][Aa][Dd][Yy]%s*", ""))
        SendChatMessage(".af party_ready" .. (readyArg ~= "" and (" " .. readyArg) or ""))
    elseif string.find(cmd, "^action%s*") or string.find(cmd, "^act%s*") then
        local subAction = string.gsub(string.gsub(cmd, "^actions?%s*", ""), "^act%s*", "")
        if subAction == "" or subAction == "help" then
            s.activeTab = 3
            AzerothFriendMasterFrame:Show()
            RefreshMasterTab()
        else
            SendChatMessage(".af action " .. subAction)
            if BotCache.name and BotCache.name ~= "" then
                SendChatMessage(subAction, "WHISPER", nil, BotCache.name)
            end
            print(COLORS.SUCCESS .. "AzerothFriend: Sent action command '" .. subAction .. "' to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
        end
    elseif cmd == "hunt" or string.find(cmd, "^hunt%s+") then
        local huntArg = Trim(string.gsub(raw, "^[Hh][Uu][Nn][Tt]%s*", ""))
        if huntArg == "" then huntArg = "status" end
        if AF_Match(huntArg, "^(%d+)$") then huntArg = "start 120 " .. huntArg end
        if BotCache.name and BotCache.name ~= "" then
            SendChatMessage(".af hunt " .. BotCache.name .. " " .. huntArg)
        else
            SendChatMessage(".af hunt " .. huntArg)
        end
    elseif head and (string.lower(head) == "lft" or string.lower(head) == "dungeon") then
        local fieldArg = Trim(tail)
        SendChatMessage(".af " .. string.lower(head) .. (fieldArg ~= "" and (" " .. fieldArg) or " status"))
    elseif head and (string.lower(head) == "hazards" or string.lower(head) == "pullpreview" or
                     string.lower(head) == "tactical" or string.lower(head) == "lootlog" or string.lower(head) == "turnin") then
        local verb = string.lower(head)
        local args = Trim(tail)
        local bot = BotCache.name
        if not bot or bot == "" then
            print("AzerothFriend: Select a companion first.")
        elseif verb == "turnin" then
            if args == "" then
                print("Usage: /af turnin <quest ID> [reward slot starting at 1]")
            else
                SendChatMessage(".af quests " .. bot .. " turnin " .. args)
            end
        elseif verb == "lootlog" then
            SendChatMessage(".af survey " .. bot .. " loot" .. (args ~= "" and (" " .. args) or ""))
        elseif args == "" then
            local surveyKind = (verb == "hazards" and " hazards") or (verb == "tactical" and " tactical") or " pull"
            SendChatMessage(".af survey " .. bot .. surveyKind)
        else
            print("Usage: /af " .. verb)
        end
    elseif cmd == "quests" or string.find(cmd, "^quests%s+") then
        local qArg = Trim(string.gsub(raw, "^[Qq][Uu][Ee][Ss][Tt][Ss]%s*", ""))
        if qArg == "" then qArg = "nearby" end
        if BotCache.name and BotCache.name ~= "" then
            SendChatMessage(".af quests " .. BotCache.name .. " " .. qArg)
        else
            SendChatMessage(".af quests " .. qArg)
        end
    elseif cmd == "personality" or string.find(cmd, "^personality%s+") then
        local pArg = Trim(string.gsub(raw, "^[Pp][Ee][Rr][Ss][Oo][Nn][Aa][Ll][Ii][Tt][Yy]%s*", ""))
        if pArg == "" or string.lower(pArg) == "list" then
            SendChatMessage(".af personality list")
        elseif BotCache.name and BotCache.name ~= "" then
            SendChatMessage(".af personality " .. BotCache.name .. " " .. pArg)
        else
            SendChatMessage(".af personality " .. pArg)
        end
    elseif string.find(cmd, "^grind") or string.find(cmd, "^roam") or string.find(cmd, "^wander") then
        local rawParam = Trim(string.lower(string.gsub(string.gsub(string.gsub(cmd, "^grind%s*", ""), "^roam%s*", ""), "^wander%s*", "")))
        if rawParam == "status" or rawParam == "cancel" then
            if BotCache.name and BotCache.name ~= "" then
                SendChatMessage(".af hunt " .. BotCache.name .. " " .. rawParam)
            else
                SendChatMessage(".af hunt " .. rawParam)
            end
        else
            local radius = tonumber(AF_Match(rawParam, "(%d+)")) or 60
            if radius < 10 then radius = 10 end
            if radius > 100 then radius = 100 end
            SendChatMessage(".af action grind_nearby {\"radius\":" .. radius .. "}")
            if BotCache.name and BotCache.name ~= "" then
                SendChatMessage("grind nearby " .. radius, "WHISPER", nil, BotCache.name)
            end
            print(COLORS.ALERT .. "AzerothFriend: " .. COLORS.RESET .. "Grind & roam nearby initiated (Radius: " .. radius .. "y, Leash: 90y max).")
        end
    elseif head and string.lower(head) == "attack" then
        local target = Trim(tail)
        SendChatMessage(target == "" and ".af run attack_my_target" or (".af run attack " .. target))
    elseif head and (string.lower(head) == "talk" or string.lower(head) == "gossip") then
        local target = Trim(tail)
        SendChatMessage(".af run talk_to" .. (target ~= "" and (" " .. target) or ""))
    elseif cmd == "interrupt" or cmd == "stopcombat" then
        SendChatMessage(cmd == "interrupt" and ".af run interrupt" or ".af run stop_combat")
    elseif head and string.lower(head) == "follow" and Trim(tail) ~= "" then
        SendChatMessage(".af action follow_target " .. Trim(tail))
    elseif cmd == "follow" then
        SendChatMessage(".af action follow")
        SendChatMessage("follow", "WHISPER", nil, BotCache.name)
        print(COLORS.SUCCESS .. "AzerothFriend: Follow command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif cmd == "hold" or cmd == "stay" or cmd == "stop" then
        SendChatMessage(".af action stop")
        SendChatMessage("stay", "WHISPER", nil, BotCache.name)
        print(COLORS.WARNING .. "AzerothFriend: Hold position command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif cmd == "flee" then
        SendChatMessage(".af action flee")
        SendChatMessage("flee", "WHISPER", nil, BotCache.name)
        print(COLORS.ALERT .. "AzerothFriend: Flee command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif cmd == "lootall" or cmd == "loot all" then
        SendChatMessage(".af action loot_all")
        SendChatMessage("loot all", "WHISPER", nil, BotCache.name)
        print(COLORS.ORANGE .. "AzerothFriend: Loot all command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif cmd == "loot" then
        SendChatMessage(".af action loot")
        SendChatMessage("loot", "WHISPER", nil, BotCache.name)
        print(COLORS.ORANGE .. "AzerothFriend: Loot command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif cmd == "rest" or cmd == "drink" or cmd == "eat" then
        SendChatMessage(".af action eat_drink")
        SendChatMessage("drink", "WHISPER", nil, BotCache.name)
        print(COLORS.CYAN .. "AzerothFriend: Rest command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif string.find(cmd, "^rpg%s*") then
        local rpgArg = Trim(string.gsub(cmd, "^rpg%s*", ""))
        if rpgArg == "" or rpgArg == "?" then
            print(COLORS.HEADER .. "Usage: /af rpg <questId> | /af rpg status <state>" .. COLORS.RESET)
        elseif AF_Match(rpgArg, "^(%d+)$") then
            SendChatMessage('.af action rpg_do_quest {"id":' .. rpgArg .. "}")
            print(COLORS.SUBHEADER .. "AzerothFriend: RPG quest command 'rpg_do_quest " .. rpgArg .. "' sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
        else
            local rpgState = Trim(string.gsub(rpgArg, "^status%s*", ""))
            if rpgState == "" then
                print(COLORS.HEADER .. "Usage: /af rpg <questId> | /af rpg status <state>" .. COLORS.RESET)
            else
                SendChatMessage('.af action rpg_status {"state":"' .. rpgState .. '"}')
                print(COLORS.SUBHEADER .. "AzerothFriend: RPG status '" .. rpgState .. "' sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
            end
        end
    elseif cmd == "accept" then
        SendChatMessage(".af action accept_all_quests")
        SendChatMessage("accept", "WHISPER", nil, BotCache.name)
        print(COLORS.SUCCESS .. "AzerothFriend: Accept quests command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif string.find(cmd, "^accept%s+") then
        local query = Trim(tail)
        local selection = string.lower(query)
        if selection == "selected" or selection == "target" then
            SendChatMessage(".af action accept_quest")
        elseif selection == "all" then
            SendChatMessage(".af action accept_all_quests")
        else
            SendChatMessage(".af action accept_quest " .. query)
        end
    elseif string.find(cmd, "^reward%s*") then
        local rewIdx = Trim(string.gsub(cmd, "^reward%s*", ""))
        if rewIdx == "" then
            print(COLORS.HEADER .. "Usage: /af reward <item|index>" .. COLORS.RESET)
        else
            SendChatMessage(".af action choose_reward " .. rewIdx)
            SendChatMessage("reward " .. rewIdx, "WHISPER", nil, BotCache.name)
            print(COLORS.SUCCESS .. "AzerothFriend: Choose reward command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
        end
    elseif cmd == "co" or cmd == "cooldowns" then
        SendChatMessage(".af action boost")
        print(COLORS.WARNING .. "AzerothFriend: Cooldowns/boost triggered for " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif cmd == "open" or cmd == "open items" then
        SendChatMessage(".af action open_items")
        SendChatMessage("open items", "WHISPER", nil, BotCache.name)
        print(COLORS.CYAN .. "AzerothFriend: Open items command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif string.find(cmd, "^open%s+%d+$") then
        local openGuid = AF_Match(cmd, "^open%s+(%d+)$")
        SendChatMessage(".af action open " .. openGuid)
        print(COLORS.CYAN .. "AzerothFriend: Open object " .. openGuid .. " sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif cmd == "trainer" or cmd == "learn" then
        SendChatMessage(".af action trainer_learn")
        SendChatMessage("trainer learn", "WHISPER", nil, BotCache.name)
        print(COLORS.CYAN .. "AzerothFriend: Trainer learn command sent to " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif cmd == "mode" or string.find(cmd, "^mode%s+") or FindModeDef(cmd) then
        local targetMode = string.lower(Trim(string.gsub(cmd, "^mode%s*", "")))
        if FindModeDef(targetMode) then
            if BotCache.name and BotCache.name ~= "" then
                SendChatMessage(".af mode " .. BotCache.name .. " " .. targetMode)
            else
                print("AzerothFriend: Select a companion first.")
            end
        else
            print(COLORS.HEADER .. "Usage: /af mode <combat|travel|idle|social|automatic>" .. COLORS.RESET)
        end
    elseif cmd == "claim" then
        SendChatMessage(".af claim " .. (BotCache.name or ""))
        print(COLORS.HEADER .. "AzerothFriend: " .. COLORS.RESET .. "Manual control requested for " .. (BotCache.name or "companion") .. ".")
        RefreshMasterTab()
    elseif cmd == "release" then
        SendChatMessage(".af release " .. (BotCache.name or ""))
        print(COLORS.HEADER .. "AzerothFriend: " .. COLORS.RESET .. "Requested end of manual control for " .. (BotCache.name or "companion") .. ". Autonomy stays off.")
        RefreshMasterTab()
    elseif string.find(cmd, "^mindset%s*") then
        print(COLORS.WARNING .. "AzerothFriend: Mindset is chosen by the companion and shown read-only. Use /af mode <combat|travel|idle|social|automatic>." .. COLORS.RESET)
    elseif cmd == "sync" or cmd == "inspect" then
        SendChatMessage(".af inspect " .. (BotCache.name or ""))
        print(COLORS.SUCCESS .. "AzerothFriend: Triggered zero-token context sync for " .. (BotCache.name or "companion") .. "." .. COLORS.RESET)
    elseif cmd == "layout" then
        s.layoutMode = (s.layoutMode == "tabbed") and "floating" or "tabbed"
        print(COLORS.HEADER .. "AzerothFriend UI: " .. COLORS.RESET .. "Layout mode set to " .. COLORS.WARNING .. s.layoutMode .. COLORS.RESET)
        ApplyLayoutMode()
    elseif string.find(cmd, "^scale%s*") then
        local scArg = Trim(string.gsub(cmd, "^scale%s*", ""))
        if scArg == "reset" or scArg == "100%" then
            local applied = ApplyMasterScale(1.0)
            print(COLORS.SUCCESS .. string.format("AzerothFriend UI: Scale reset to %d%%.", math.floor(applied * 100 + 0.5)) .. COLORS.RESET)
        elseif scArg == "" then
            local cur = tonumber(GetSettings().uiScale) or 1.0
            print(COLORS.HEADER .. string.format("AzerothFriend UI: Current scale is %d%% (usage: /af scale <0.65..1.35 | reset>).", math.floor(cur * 100 + 0.5)) .. COLORS.RESET)
        else
            scArg = string.gsub(scArg, "%%", "")
            local num = tonumber(scArg)
            if not num then
                print(COLORS.WARNING .. "Usage: /af scale <0.65..1.35 | 65..135 | reset>" .. COLORS.RESET)
            else
                local applied = ApplyMasterScale(num)
                print(COLORS.SUCCESS .. string.format("AzerothFriend UI: Scale set to %d%%.", math.floor(applied * 100 + 0.5)) .. COLORS.RESET)
            end
        end
    elseif cmd == "reset" then
        AzerothFriendMasterFrame:ClearAllPoints()
        AzerothFriendMasterFrame:SetPoint("CENTER", UIParent, "CENTER", 0, 50)
        AF_SetSize(AzerothFriendMasterFrame, 980, 620)
        ApplyMasterScale(1.0)
        s.frames = {}
        SaveFramePosition(AzerothFriendMasterFrame)
        print(COLORS.SUCCESS .. "AzerothFriend UI: Frame position and scale reset." .. COLORS.RESET)
    else
        print(COLORS.HEADER .. "=== AzerothFriend Companion UI Commands ===" .. COLORS.RESET)
        print(COLORS.SUBHEADER .. "/af | /afm | /om" .. COLORS.RESET .. " - Toggle unified Master HUD & Monitor")
        print(COLORS.SUBHEADER .. "/af overview | /af thoughts | /af actions | /af events | /af planner | /af party" .. COLORS.RESET .. " - Switch HUD tabs")
        print(COLORS.SUBHEADER .. "/af goal set [text] | /af autonomy on|off | /af autopilot [on|off|auto|status] | /af mode <mode>" .. COLORS.RESET .. " - Goal, autonomy & posture")
        print(COLORS.SUBHEADER .. "/af attack [name] | /af follow [member] | /af interrupt | /af stopcombat | /af stay | /af flee | /af grind [radius]" .. COLORS.RESET .. " - Tactical movement & combat")
        print(COLORS.SUBHEADER .. "/af loot [all] | /af open | /af gear | /af bags | /af diag" .. COLORS.RESET .. " - Loot, items, gear, bags & diagnostics")
        print(COLORS.SUBHEADER .. "/af talk [NPC] | /af accept [selected|id|title|all] | /af turnin <quest ID> [reward slot]" .. COLORS.RESET .. " - NPCs & quests")
        print(COLORS.SUBHEADER .. "/af hazards | /af pullpreview | /af lootlog [before]" .. COLORS.RESET .. " - Field reports")
        print(COLORS.SUBHEADER .. "/af lft [status|join|role|accept|leave|listings]" .. COLORS.RESET .. " - Native group finder")
        print(COLORS.SUBHEADER .. "/af dungeon [list|here|start|status|pause|resume|skip|stop]" .. COLORS.RESET .. " - Native dungeon and raid runs")
        print(COLORS.SUBHEADER .. "/af co | /af trainer | /af rest | /af cast <spell>" .. COLORS.RESET .. " - Cooldowns, trainer, rest & spells")
        print(COLORS.SUBHEADER .. "/af run <action|@role|help> | /af order <@role> <action>" .. COLORS.RESET .. " - Typed server actions & role orders")
        print(COLORS.SUBHEADER .. "/af cancel [scope] | /af ready [@role]" .. COLORS.RESET .. " - Cancel pending work & party readiness")
        print(COLORS.SUBHEADER .. "/af action [command] | /af fav [list|add|remove|move|run|clear]" .. COLORS.RESET .. " - Catalog actions & favorites")
        print(COLORS.SUBHEADER .. "/af api | /af catalog" .. COLORS.RESET .. " - Open Bot API contracts, authority, and verified outcomes")
        print(COLORS.SUBHEADER .. "/af claim | /af release" .. COLORS.RESET .. " - Take or end manual control")
        print(COLORS.SUBHEADER .. "/af context | /af debug | /af sync" .. COLORS.RESET .. " - Zero-token inspection & sync")
        print(COLORS.SUBHEADER .. "/af feedback <note> | /af feedback log" .. COLORS.RESET .. " - Save or list local HUD feedback notes")
        print(COLORS.SUBHEADER .. "/af minimap | /af layout | /af scale <0.65..1.35|reset> | /af reset" .. COLORS.RESET .. " - UI layout, scale & minimap toggle")
    end
end
