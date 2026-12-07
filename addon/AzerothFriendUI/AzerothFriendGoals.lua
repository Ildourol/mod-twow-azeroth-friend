-- Companion Memory & Log panel and slash command helpers (Lua 5.0 / Interface 11200).
local state = { status = "Unknown", memory_summary = "", suggested_actions = "", action_summary = "", history = "", players = "" }
local botStates = {}
local panel, body, autonomyButton, statusText
local goalButtons = {}

AzerothFriendGoalState = state
function AFGetGoalState() return state end

local function settings()
    AzerothFriendUIDB = AzerothFriendUIDB or {}
    local key = (GetRealmName() or "") .. ":" .. (UnitName("player") or "")
    AzerothFriendUIDB.goalPanels = AzerothFriendUIDB.goalPanels or {}
    AzerothFriendUIDB.goalPanels[key] = AzerothFriendUIDB.goalPanels[key] or {}
    return AzerothFriendUIDB.goalPanels[key]
end

local function refresh()
    if not body then return end
    local function section(label, value, empty)
        if value == nil or value == "" then value = empty end
        return "|cffffd27a" .. label .. "|r\n" .. tostring(value)
    end
    statusText:SetText((state.bot or "Select a companion in the roster") ..
        "  |  Autonomy: " .. (state.enabled and "On" or "Off") ..
        "  |  Status: " .. (state.status or "Unknown"))
    local text = table.concat({
        section("Memory & Log Summary", state.memory_summary, "No memory summary reported yet."),
        section("Suggested actions", state.suggested_actions, "No suggestions yet."),
        section("Suggestion summary", state.action_summary, "No summary yet."),
        section("Recent actions", state.history, "No recent actions reported."),
        section("Nearby players", state.players, "No nearby players reported."),
    }, "\n\n")
    body:SetText(text)
    local height = AF_EstimateTextHeight(text, body:GetWidth(), 280)
    body:SetHeight(height)
    body:GetParent():SetHeight(height)
    AF_SyncScrollFrame(getglobal("AzerothFriendGoalScroll"), false)

    autonomyButton:SetText(state.enabled and "Autonomy: On" or "Autonomy: Off")
    local hasBot = state.bot and state.bot ~= ""
    for _, button in ipairs(goalButtons) do
        if hasBot then button:Enable() else button:Disable() end
    end
end

function AFSelectGoalBot(name)
    if state.bot == name then return end
    if state.bot then botStates[state.bot] = state end
    state = botStates[name] or { bot = name, status = "Unknown", memory_summary = "", suggested_actions = "", action_summary = "", history = "", players = "" }
    AzerothFriendGoalState = state
    refresh()
end

function AFProcessExtension(message)
    if type(message) ~= "string" then return false end
    local tag, data = AF_Match(message, "^%[(FRIEND_%u+)%]%s*(.*)$")
    if tag == "FRIEND_GOAL" then
        local decoded = AFDecodeObject(data)
        if not decoded then return true end
        for k, v in pairs(decoded) do state[k] = v end
    elseif tag == "FRIEND_HISTORY" then
        state.history = data
    elseif tag == "FRIEND_PLAYERS" then
        state.players = data
    else
        return false
    end
    refresh()
    return true
end

local function send(command)
    local kind, rest = AF_Match(command, "^(%S+)%s*(.*)$")
    kind = kind and string.lower(kind) or ""
    rest = rest or ""
    if kind == "inspect" then
        if state.bot and state.bot ~= "" then
            SendChatMessage(".azerothfriend inspect " .. state.bot, "SAY")
        end
        return
    end
    if kind == "action" then
        kind = "bot"
    elseif kind == "goal" then
        local sub, gtext = AF_Match(rest, "^(%S+)%s*(.*)$")
        sub = sub and string.lower(sub) or ""
        if sub == "set" then
            rest = gtext or ""
        elseif sub == "longterm" then
            rest = "longterm " .. (gtext or "")
        elseif sub == "clear" then
            rest = "clear"
        end
    end
    if state.bot and state.bot ~= "" and (kind == "goal" or kind == "memory" or kind == "autonomy" or kind == "autopilot" or kind == "bot" or kind == "mode" or kind == "suggest" or kind == "run" or kind == "hunt" or kind == "quests" or (kind == "personality" and string.lower(rest) ~= "list")) then
        local first = AF_Match(rest, "^(%S+)")
        local isRoleSelector = (kind == "run") and first and string.sub(first, 1, 1) == "@"
        if first ~= state.bot and not isRoleSelector then
            if rest ~= "" then
                command = kind .. " " .. state.bot .. " " .. rest
            else
                command = kind .. " " .. state.bot
            end
        else
            command = kind .. (rest ~= "" and (" " .. rest) or "")
        end
    else
        command = kind .. (rest ~= "" and (" " .. rest) or "")
    end
    SendChatMessage(".azerothfriend " .. command, "SAY")
end

local function create()
    if panel then return end
    panel = CreateFrame("Frame", "AzerothFriendGoalPanel", UIParent)
    panel:SetWidth(600)
    panel:SetHeight(480)
    if panel.SetClampedToScreen then panel:SetClampedToScreen(true) end
    panel:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
    panel:SetMovable(true)
    panel:EnableMouse(true)
    panel:SetResizable(true)
    if panel.SetMinResize then panel:SetMinResize(600, 350) end
    panel:SetBackdrop({
        bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true, tileSize = 16, edgeSize = 16,
        insets = { left = 4, right = 4, top = 4, bottom = 4 }
    })
    panel:SetBackdropColor(0.06, 0.07, 0.10, 0.62)
    panel:SetBackdropBorderColor(0.38, 0.44, 0.55, 0.85)
    panel:RegisterForDrag("LeftButton")
    panel:SetScript("OnDragStart", function() this:StartMoving() end)
    local function save()
        panel:StopMovingOrSizing()
        if panel:GetWidth() < 600 then panel:SetWidth(600) end
        if panel:GetHeight() < 350 then panel:SetHeight(350) end
        local s = settings()
        local point, _, relativePoint, x, y = panel:GetPoint()
        s.point, s.relativePoint, s.x, s.y = point, relativePoint, x, y
        s.width, s.height = panel:GetWidth(), panel:GetHeight()
    end
    panel:SetScript("OnDragStop", save)

    local title = panel:CreateFontString(nil, "OVERLAY", "GameFontNormalLarge")
    title:SetPoint("TOPLEFT", panel, "TOPLEFT", 16, -16)
    title:SetText("Companion Memory & Log")

    statusText = panel:CreateFontString("AzerothFriendGoalStatus", "OVERLAY", "GameFontHighlightSmall")
    statusText:SetPoint("TOPLEFT", panel, "TOPLEFT", 20, -43)
    statusText:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -32, -43)
    statusText:SetJustifyH("LEFT")

    local headerDiv = panel:CreateTexture(nil, "ARTWORK")
    headerDiv:SetHeight(1)
    headerDiv:SetPoint("TOPLEFT", panel, "TOPLEFT", 16, -58)
    headerDiv:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -16, -58)
    headerDiv:SetTexture(0.30, 0.62, 1.00, 0.45)

    local close = CreateFrame("Button", nil, panel, "UIPanelCloseButton")
    close:SetPoint("TOPRIGHT", panel, "TOPRIGHT", 0, 0)
    close:SetScript("OnClick", function() settings().visible = false; panel:Hide() end)

    local controls = {
        { "Clear", "Clear", function() send("memory clear") end },
        { "Suggest", "Suggest", function() if AFRequestSuggestions then AFRequestSuggestions("both") else send("suggest both") end end },
        { "Autonomy", "Autonomy: Off", function() send(state.enabled and "autonomy off" or "autonomy on") end },
        { "Refresh", "Refresh", function() send("inspect") end },
    }
    for i, control in ipairs(controls) do
        local button = CreateFrame("Button", "AzerothFriendGoal" .. control[1], panel, "UIPanelButtonTemplate")
        button:SetWidth(control[1] == "Autonomy" and 116 or 88)
        button:SetHeight(24)
        if i == 4 then
            button:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -18, -68)
        else
            button:SetPoint("TOPLEFT", panel, "TOPLEFT", 18 + (i - 1) * 94, -68)
        end
        button:SetText(control[2])
        button:SetScript("OnClick", control[3])
        table.insert(goalButtons, button)
        if control[1] == "Autonomy" then autonomyButton = button end
    end

    local scrollBg = CreateFrame("Frame", nil, panel)
    scrollBg:SetPoint("TOPLEFT", panel, "TOPLEFT", 16, -100)
    scrollBg:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", -16, 16)
    scrollBg:SetBackdrop({
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true, tileSize = 10, edgeSize = 10,
        insets = { left = 2, right = 2, top = 2, bottom = 2 }
    })
    scrollBg:SetBackdropColor(0.05, 0.06, 0.09, 0.52)
    scrollBg:SetBackdropBorderColor(0.38, 0.44, 0.55, 0.85)

    local scroll = CreateFrame("ScrollFrame", "AzerothFriendGoalScroll", panel, "UIPanelScrollFrameTemplate")
    scroll:SetPoint("TOPLEFT", scrollBg, "TOPLEFT", 6, -6)
    scroll:SetPoint("BOTTOMRIGHT", scrollBg, "BOTTOMRIGHT", -24, 6)
    scroll:SetFrameLevel(scrollBg:GetFrameLevel() + 1)
    local child = CreateFrame("Frame", nil, scroll)
    child:SetWidth(540)
    child:SetHeight(1000)
    body = child:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    body:SetPoint("TOPLEFT", child, "TOPLEFT", 0, 0)
    body:SetWidth(530)
    body:SetJustifyH("LEFT")
    body:SetJustifyV("TOP")
    scroll:SetScrollChild(child)
    if AF_EnableMouseWheelScroll then
        AF_EnableMouseWheelScroll(scroll)
    end

    panel:SetScript("OnSizeChanged", function()
        local width = panel:GetWidth()
        if width < 600 then width = 600 end
        child:SetWidth(width - 60)
        body:SetWidth(width - 65)
        refresh()
        child:SetHeight(body:GetHeight())
        if AF_SyncScrollFrame then
            AF_SyncScrollFrame(scroll, false)
        end
    end)

    local grip = CreateFrame("Button", nil, panel)
    grip:SetWidth(20)
    grip:SetHeight(20)
    grip:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", 0, 0)
    grip:SetNormalTexture("Interface\\ChatFrame\\UI-ChatIM-SizeGrabber-Up")
    grip:SetScript("OnMouseDown", function() panel:StartSizing("BOTTOMRIGHT") end)
    grip:SetScript("OnMouseUp", save)

    local s = settings()
    if s.point and s.relativePoint and tonumber(s.x) and tonumber(s.y) then
        panel:ClearAllPoints()
        panel:SetPoint(s.point, UIParent, s.relativePoint, s.x, s.y)
    end
    if s.width and s.height then
        panel:SetWidth(math.max(600, tonumber(s.width) or 600))
        panel:SetHeight(math.max(350, tonumber(s.height) or 480))
    end
    panel:Hide()
    refresh()
end

function AFHandleSlash(input)
    local command, rest = AF_Match(input or "", "^%s*(%S+)%s*(.-)%s*$")
    command = command and string.lower(command) or ""
    rest = rest or ""
    if command == "goals" then
        create()
        if panel:IsShown() then
            panel:Hide()
        else
            panel:Show()
        end
        settings().visible = panel:IsShown()
        return true
    end
    if command == "suggest" or command == "generate" then
        local scope = (rest ~= "") and string.lower(rest) or "both"
        if AFRequestSuggestions then AFRequestSuggestions(scope) else send("suggest " .. scope) end
        return true
    end
    if command == "hunt" then
        local arg = (rest ~= "") and rest or "status"
        if AF_Match(arg, "^(%d+)$") then
            send("hunt start 120 " .. arg)
        else
            send("hunt " .. arg)
        end
        return true
    end
    if command == "grind" or command == "roam" or command == "wander" then
        local lowerRest = string.lower(rest)
        if lowerRest == "status" or lowerRest == "cancel" then
            send("hunt " .. lowerRest)
            return true
        end
        local radius = tonumber(AF_Match(rest, "(%d+)")) or 60
        if radius < 10 then radius = 10 end
        if radius > 100 then radius = 100 end
        send('action grind_nearby {"radius":' .. radius .. "}")
        return true
    end
    if command == "quests" then
        send("quests " .. ((rest ~= "") and rest or "nearby"))
        return true
    end
    if command == "personality" then
        send("personality " .. ((rest ~= "") and rest or "list"))
        return true
    end
    if command == "autopilot" and rest ~= "" then
        send("autopilot " .. rest)
        return true
    end
    if command == "cast" then
        if rest ~= "" then
            send("run cast " .. rest)
        end
        return true
    end
    if command == "goal" or command == "autonomy" then
        send(command .. " " .. rest)
        return true
    end
    return false
end

local events = CreateFrame("Frame")
events:RegisterEvent("PLAYER_ENTERING_WORLD")
events:SetScript("OnEvent", function()
    create()
    if settings().visible then
        panel:Show()
    end
end)
