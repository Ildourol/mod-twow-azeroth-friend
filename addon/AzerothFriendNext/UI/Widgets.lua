-- AzerothFriendNext: Widgets.lua
-- Reusable Vanilla 1.12.1 pure-Lua widget builders (zero modern templates).

local Widgets = {}
AFN.Widgets = Widgets

function Widgets.CreateLabel(parent, fontObj, text, anchor, relFrame, relPoint, x, y, width)
    local fs = parent:CreateFontString(nil, "OVERLAY", fontObj or AFN.Theme.FONT_BODY)
    fs:SetJustifyH("LEFT")
    fs:SetText(tostring(text or ""))
    if anchor then
        fs:SetPoint(anchor, relFrame or parent, relPoint or anchor, x or 0, y or 0)
    end
    if width then
        fs:SetWidth(width)
    end
    return fs
end

function Widgets.CreateCard(parent, width, height, x, y)
    local f = CreateFrame("Frame", nil, parent)
    f:SetWidth(width or 200)
    f:SetHeight(height or 80)
    f:SetPoint("TOPLEFT", parent, "TOPLEFT", x or 0, y or 0)
    AFN.Theme.ApplyBackdrop(f, AFN.Theme.COLORS.card, AFN.Theme.COLORS.border)
    return f
end

function Widgets.CreateButton(parent, label, width, height, onClick, tooltipText)
    local btn = CreateFrame("Button", nil, parent)
    btn:SetWidth(width or 92)
    btn:SetHeight(height or 22)
    AFN.Theme.ApplyBackdrop(btn, { 0.14, 0.19, 0.27, 0.95 }, AFN.Theme.COLORS.border)

    local fs = btn:CreateFontString(nil, "OVERLAY", AFN.Theme.FONT_BODY)
    fs:SetPoint("CENTER", btn, "CENTER", 0, 0)
    fs:SetText(tostring(label or "Button"))
    btn._label = fs

    btn:SetScript("OnEnter", function()
        AFN.Theme.ApplyBackdrop(this, { 0.20, 0.28, 0.40, 0.98 }, AFN.Theme.COLORS.accent)
        if tooltipText and GameTooltip then
            GameTooltip:SetOwner(this, "ANCHOR_RIGHT")
            GameTooltip:SetText(tostring(label or ""), 1, 0.85, 0.35)
            GameTooltip:AddLine(tostring(tooltipText), 0.9, 0.9, 0.9, 1)
            GameTooltip:Show()
        end
    end)
    btn:SetScript("OnLeave", function()
        AFN.Theme.ApplyBackdrop(this, { 0.14, 0.19, 0.27, 0.95 }, AFN.Theme.COLORS.border)
        if GameTooltip then
            GameTooltip:Hide()
        end
    end)
    if onClick then
        btn:SetScript("OnClick", function()
            AFN.SafeCall(onClick, this)
        end)
    end

    function btn:SetLabel(text)
        self._label:SetText(tostring(text or ""))
    end
    function btn:SetEnabledState(enabled)
        if enabled then
            self:Enable()
            self._label:SetTextColor(0.95, 0.96, 0.98)
        else
            self:Disable()
            self._label:SetTextColor(0.50, 0.54, 0.60)
        end
    end
    return btn
end

function Widgets.CreateEditBox(parent, width, height, onEnter)
    local eb = CreateFrame("EditBox", nil, parent)
    eb:SetWidth(width or 180)
    eb:SetHeight(height or 22)
    eb:SetAutoFocus(false)
    eb:SetFontObject(AFN.Theme.FONT_BODY)
    eb:SetTextInsets(6, 6, 2, 2)
    AFN.Theme.ApplyBackdrop(eb, { 0.04, 0.05, 0.08, 0.96 }, AFN.Theme.COLORS.border)
    eb:SetScript("OnEscapePressed", function()
        this:ClearFocus()
    end)
    if onEnter then
        eb:SetScript("OnEnterPressed", function()
            local val = this:GetText()
            this:ClearFocus()
            AFN.SafeCall(onEnter, val, this)
        end)
    end
    return eb
end

function Widgets.CreateTextArea(parent, width, height, x, y, maxLines)
    local card = Widgets.CreateCard(parent, width, height, x, y)
    local fs = card:CreateFontString(nil, "OVERLAY", AFN.Theme.FONT_BODY)
    fs:SetPoint("TOPLEFT", card, "TOPLEFT", 8, -8)
    fs:SetPoint("BOTTOMRIGHT", card, "BOTTOMRIGHT", -8, 8)
    fs:SetJustifyH("LEFT")
    fs:SetJustifyV("TOP")
    card._text = fs
    card._maxLines = maxLines or 18
    function card:SetLines(lines)
        if type(lines) ~= "table" or table.getn(lines) == 0 then
            self._text:SetText(AFN.Theme.HEX.MUTED .. "(none)" .. AFN.Theme.HEX.RESET)
            return
        end
        local slice = {}
        local n = table.getn(lines)
        local startIdx = 1
        if n > self._maxLines then
            startIdx = n - self._maxLines + 1
        end
        local i
        for i = startIdx, n do
            table.insert(slice, tostring(lines[i]))
        end
        self._text:SetText(table.concat(slice, "\n"))
    end
    return card
end

-- Reusable confirmation dialog for destructive/bulk actions (no accidental clicks).
function Widgets.Confirm(title, message, onConfirm)
    if type(StaticPopupDialogs) == "table" and type(StaticPopup_Show) == "function" then
        StaticPopupDialogs["AFN_CONFIRM_DIALOG"] = {
            text = tostring(title or "Confirm") .. "\n\n" .. tostring(message or ""),
            button1 = "Confirm",
            button2 = "Cancel",
            OnAccept = function()
                if type(onConfirm) == "function" then
                    AFN.SafeCall(onConfirm)
                end
            end,
            timeout = 0,
            whileDead = 1,
            hideOnEscape = 1,
        }
        StaticPopup_Show("AFN_CONFIRM_DIALOG")
        return
    end
    -- Non-WoW fallback: do NOT auto-execute silently.
    AFN.Print("Confirmation required: " .. tostring(title or "") .. " - " .. tostring(message or ""))
end
