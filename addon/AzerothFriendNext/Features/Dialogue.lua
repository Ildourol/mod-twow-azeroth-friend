-- AzerothFriendNext: Features/Dialogue.lua (Feature C, N & V5-B)
-- Safe bounded conversation workspace: defaults to Local Draft (never leaks
-- private drafts to public SAY/PARTY unless the user explicitly sends to chat).

local Dialogue = { _refs = {}, _channel = "LOCAL" }

local function Refresh()
    if not Dialogue._refs.log then return end
    local lines = {}
    local list = AFN.Store.notes.dialogue
    local i
    for i = 1, table.getn(list) do
        local e = list[i]
        table.insert(lines, "[" .. e.ts .. "] [" .. e.channel .. "|" .. e.kind .. "] " .. e.speaker .. ": " .. e.text)
    end
    Dialogue._refs.log:SetLines(lines)
    if Dialogue._refs.chanBtn then
        Dialogue._refs.chanBtn:SetLabel("Mode: " .. Dialogue._channel)
    end
end

local function SubmitText(raw)
    local msg = AFN.Compat.Trim(raw)
    if msg == "" then return end
    local bot = AFN.Store.GetSelectedBot() or "Companion"
    if Dialogue._channel == "LOCAL" then
        AFN.Store.AddDialogue("You", "local", msg, "draft", bot)
    elseif Dialogue._channel == "PARTY" then
        -- V6 3.7: Validate group availability; NEVER silently fall back to SAY.
        if not AFN.Store.observed.inGroup then
            AFN.Store.AddNotification("warn", "dialogue", "Not in a party. Saved message as LOCAL draft instead.")
            AFN.Store.AddDialogue("You", "local", msg, "draft", bot)
        else
            local ok, err = AFN.Compat.SendChat(msg, "PARTY")
            AFN.Store.AddDialogue("You", "party", msg, ok and "speech" or ("failed:" .. tostring(err)), bot)
        end
    else
        local ok, err = AFN.Compat.SendChat(msg, "SAY")
        AFN.Store.AddDialogue("You", "say", msg, ok and "speech" or ("failed:" .. tostring(err)), bot)
    end
    Refresh()
end

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Companion Dialogue" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    Dialogue._refs.log = AFN.Widgets.CreateTextArea(panel, 668, 340, 8, -36, 20)

    local eb = AFN.Widgets.CreateEditBox(panel, 404, 24, function(val, box)
        box:SetText("")
        SubmitText(val)
    end)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -388)
    Dialogue._refs.input = eb

    local btnChan = AFN.Widgets.CreateButton(panel, "Mode: LOCAL", 92, 24, function()
        if Dialogue._channel == "LOCAL" then
            Dialogue._channel = "PARTY"
        elseif Dialogue._channel == "PARTY" then
            Dialogue._channel = "SAY"
        else
            Dialogue._channel = "LOCAL"
        end
        Refresh()
    end, "Toggle send channel: LOCAL (private draft), PARTY, or SAY")
    btnChan:SetPoint("LEFT", eb, "RIGHT", 6, 0)
    Dialogue._refs.chanBtn = btnChan

    local btnSend = AFN.Widgets.CreateButton(panel, "Send", 76, 24, function()
        local val = eb:GetText()
        eb:SetText("")
        SubmitText(val)
    end, "Save draft locally or send to selected chat channel")
    btnSend:SetPoint("LEFT", btnChan, "RIGHT", 6, 0)

    local btnClear = AFN.Widgets.CreateButton(panel, "Clear", 76, 24, function()
        AFN.Widgets.Confirm("Clear Dialogue", "Clear local conversation history?", function()
            AFN.Store.notes.dialogue = {}
            Refresh()
        end)
    end, "Clear local conversation log")
    btnClear:SetPoint("LEFT", btnSend, "RIGHT", 6, 0)

    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_SMALL, "Default mode is LOCAL (private draft). Never auto-broadcasts drafts to SAY/PARTY.", "TOPLEFT", panel, "TOPLEFT", 8, -420)
end

AFN.Navigation.RegisterTab("dialogue", "Dialogue", { build = Build, refresh = Refresh })
