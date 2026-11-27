-- Goal controls and BotBuddy-inspired command/player inspectors (Lua 5.0 / Interface 11200).
local state = { status = "Unknown", goal = "", progress = "", result = "", history = "", players = "" }
local botStates = {}
local panel, body, goalEdit, longGoalEdit, autonomyButton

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
    local actionText = ""
    if state.suggested_actions and state.suggested_actions ~= "" then
        actionText = "\n\nSuggested Actions (AI Recommendation):\n" .. state.suggested_actions
        if state.action_summary and state.action_summary ~= "" then
            actionText = actionText .. " (" .. state.action_summary .. ")"
        end
    end
    local text = "Companion: " .. (state.bot or "unavailable") .. "\nAutonomy: " ..
        (state.enabled and "ON" or "OFF") .. " | Goal: " .. (state.status or "Unknown") ..
        "\n\nCore purpose (long-term):\n" .. (state.long_goal or "not set") ..
        "\n\n" .. (state.goal or "") .. "\n" .. (state.progress or "") .. "\n" .. (state.result or "") ..
        actionText ..
        "\n\nLast five actions (dispatch is not completion):\n" .. (state.history or "") ..
        "\nNearby players:\n" .. (state.players or "")
    body:SetText(text)
    local h = AF_EstimateTextHeight(text, body:GetWidth(), 300)
    body:SetHeight(h)
    if body:GetParent() and body:GetParent().SetHeight then
        body:GetParent():SetHeight(h)
    end
    if autonomyButton then
        autonomyButton:SetText(state.enabled and "Disable" or "Enable")
    end
    if goalEdit and not AF_HasFocus(goalEdit) then
        goalEdit:SetText(state.goal or "")
    end
    if longGoalEdit and not AF_HasFocus(longGoalEdit) then
        longGoalEdit:SetText(state.long_goal or "")
    end
end

function AFSelectGoalBot(name)
    if state.bot == name then return end
    if state.bot then botStates[state.bot] = state end
    state = botStates[name] or { bot = name, status = "Unknown", goal = "", progress = "", result = "", history = "", players = "" }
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
        else
            SendChatMessage(".azerothfriend bots", "SAY")
        end
        return
    end
    if kind == "action" then
        kind = "bot"
    elseif kind == "goal" then
        local sub, gtext = AF_Match(rest, "^(%S+)%s*(.*)$")
        if sub == "set" or sub == "longterm" then
            rest = gtext or ""
        elseif sub == "clear" then
            rest = "clear"
        end
    end
    if state.bot and (kind == "goal" or kind == "autonomy" or kind == "autopilot" or kind == "bot" or kind == "mode" or kind == "suggest") then
        if rest ~= "" then
            command = kind .. " " .. state.bot .. " " .. rest
        else
            command = kind .. " " .. state.bot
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
    panel:SetHeight(500)
    panel:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
    panel:SetMovable(true)
    panel:EnableMouse(true)
    panel:SetResizable(true)
    panel:SetBackdrop({
        bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true, tileSize = 16, edgeSize = 16,
        insets = { left = 4, right = 4, top = 4, bottom = 4 }
    })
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
    title:SetText("AzerothFriend: Goal and command history")

    local close = CreateFrame("Button", nil, panel, "UIPanelCloseButton")
    close:SetPoint("TOPRIGHT", panel, "TOPRIGHT", 0, 0)
    close:SetScript("OnClick", function() settings().visible = false; panel:Hide() end)

    goalEdit = CreateFrame("EditBox", nil, panel, "InputBoxTemplate")
    goalEdit:SetHeight(24)
    goalEdit:SetPoint("TOPLEFT", panel, "TOPLEFT", 20, -50)
    goalEdit:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -20, -50)
    goalEdit:SetAutoFocus(false)
    goalEdit:SetMaxLetters(255)
    AF_TrackFocus(goalEdit)
    goalEdit:SetScript("OnEscapePressed", function() this:ClearFocus() end)

    longGoalEdit = CreateFrame("EditBox", nil, panel, "InputBoxTemplate")
    longGoalEdit:SetHeight(24)
    longGoalEdit:SetPoint("TOPLEFT", panel, "TOPLEFT", 20, -78)
    longGoalEdit:SetPoint("TOPRIGHT", panel, "TOPRIGHT", -20, -78)
    longGoalEdit:SetAutoFocus(false)
    longGoalEdit:SetMaxLetters(2000)
    AF_TrackFocus(longGoalEdit)
    longGoalEdit:SetScript("OnEscapePressed", function() this:ClearFocus() end)

    local controls = {
        { "Set goal", function() send("goal set " .. (goalEdit:GetText() or "")); goalEdit:ClearFocus() end },
        { "Set purpose", function() send("goal longterm " .. (longGoalEdit:GetText() or "")); longGoalEdit:ClearFocus() end },
        { "Suggest", function() if AFRequestSuggestions then AFRequestSuggestions("both") else send("suggest both") end end },
        { "Enable", function() send(state.enabled and "autonomy off" or "autonomy on") end },
        { "Pause", function() send("goal pause") end },
        { "Resume", function() send("goal resume") end },
        { "Complete", function() send("goal complete") end },
        { "Clear", function() send("goal clear") end },
        { "Sync", function() send("inspect") end }
    }
    for i = 1, table.getn(controls) do
        local control = controls[i]
        local button = CreateFrame("Button", nil, panel, "UIPanelButtonTemplate")
        button:SetWidth(60)
        button:SetHeight(24)
        button:SetPoint("TOPLEFT", panel, "TOPLEFT", 14 + (i - 1) * 64, -112)
        button:SetText(control[1])
        button:SetScript("OnClick", control[2])
        if i == 4 then autonomyButton = button end
    end

    local scroll = CreateFrame("ScrollFrame", "AzerothFriendGoalScroll", panel, "UIPanelScrollFrameTemplate")
    scroll:SetPoint("TOPLEFT", panel, "TOPLEFT", 18, -146)
    scroll:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", -32, 20)
    local child = CreateFrame("Frame", nil, scroll)
    child:SetWidth(540)
    child:SetHeight(1000)
    body = child:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    body:SetPoint("TOPLEFT", child, "TOPLEFT", 0, 0)
    body:SetWidth(530)
    body:SetJustifyH("LEFT")
    body:SetJustifyV("TOP")
    scroll:SetScrollChild(child)

    panel:SetScript("OnSizeChanged", function()
        local width = this:GetWidth()
        if width < 600 then width = 600 end
        child:SetWidth(width - 60)
        body:SetWidth(width - 65)
        refresh()
        child:SetHeight(body:GetHeight())
    end)

    local grip = CreateFrame("Button", nil, panel)
    grip:SetWidth(20)
    grip:SetHeight(20)
    grip:SetPoint("BOTTOMRIGHT", panel, "BOTTOMRIGHT", 0, 0)
    grip:SetNormalTexture("Interface\\ChatFrame\\UI-ChatIM-SizeGrabber-Up")
    grip:SetScript("OnMouseDown", function() panel:StartSizing("BOTTOMRIGHT") end)
    grip:SetScript("OnMouseUp", save)

    local s = settings()
    if s.point then
        panel:ClearAllPoints()
        panel:SetPoint(s.point, UIParent, s.relativePoint, s.x, s.y)
    end
    if s.width and s.height then
        panel:SetWidth(s.width)
        panel:SetHeight(s.height)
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
            send("inspect")
        end
        settings().visible = panel:IsShown()
        return true
    end
    if command == "suggest" or command == "generate" then
        local scope = (rest ~= "") and string.lower(rest) or "both"
        if AFRequestSuggestions then AFRequestSuggestions(scope) else send("suggest " .. scope) end
        return true
    end
    if command == "grind" or command == "hunt" or command == "roam" or command == "wander" then
        local radius = tonumber(AF_Match(rest, "(%d+)")) or 60
        if radius < 10 then radius = 10 end
        if radius > 100 then radius = 100 end
        send('action grind_nearby {"radius":' .. radius .. "}")
        return true
    end
    if command == "goal" or command == "autonomy" or command == "cast" then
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
