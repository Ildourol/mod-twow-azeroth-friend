-- AzerothFriendNext: Features/Dialogue.lua (Feature C & N)
-- Bounded conversation log distinguishing speech, events, proposals, confirmed & errors.

local Dialogue = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Companion Dialogue" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    Dialogue._refs.log = AFN.Widgets.CreateTextArea(panel, 668, 340, 8, -36, 20)

    local eb = AFN.Widgets.CreateEditBox(panel, 500, 24, function(val)
        local msg = AFN.Compat.Trim(val)
        if msg ~= "" then
            local bot = AFN.Store.GetSelectedBot() or "Companion"
            AFN.Store.AddDialogue("You", "local", msg, "draft", bot)
            AFN.Compat.SendChat(msg, AFN.Store.observed.inGroup and "PARTY" or "SAY")
            Refresh()
        end
    end)
    eb:SetPoint("TOPLEFT", panel, "TOPLEFT", 8, -388)
    Dialogue._refs.input = eb

    local btnSend = AFN.Widgets.CreateButton(panel, "Send", 76, 24, function()
        local msg = AFN.Compat.Trim(eb:GetText())
        if msg ~= "" then
            eb:SetText("")
            local bot = AFN.Store.GetSelectedBot() or "Companion"
            AFN.Store.AddDialogue("You", "local", msg, "draft", bot)
            AFN.Compat.SendChat(msg, AFN.Store.observed.inGroup and "PARTY" or "SAY")
            Refresh()
        end
    end, "Send message to party/say and log locally")
    btnSend:SetPoint("LEFT", eb, "RIGHT", 6, 0)

    local btnClear = AFN.Widgets.CreateButton(panel, "Clear", 76, 24, function()
        AFN.Store.notes.dialogue = {}
        Refresh()
    end, "Clear local conversation log")
    btnClear:SetPoint("LEFT", btnSend, "RIGHT", 6, 0)

    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_SMALL, "Voice integration: optional / not required (text fallback always active).", "TOPLEFT", panel, "TOPLEFT", 8, -420)
end

function Refresh()
    if not Dialogue._refs.log then return end
    local lines = {}
    local list = AFN.Store.notes.dialogue
    local i
    for i = 1, table.getn(list) do
        local e = list[i]
        table.insert(lines, "[" .. e.ts .. "] [" .. e.kind .. "] " .. e.speaker .. ": " .. e.text)
    end
    Dialogue._refs.log:SetLines(lines)
end

AFN.Navigation.RegisterTab("dialogue", "Dialogue", { build = Build, refresh = Refresh })
