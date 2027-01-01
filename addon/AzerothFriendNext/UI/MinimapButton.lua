-- AzerothFriendNext: MinimapButton.lua
-- Draggable minimap launcher saving minimapAngle to AzerothFriendNextDB.
-- Left-click: toggle main window, Right-click: HUD, Drag: move around minimap.

local MM = {
    button = nil,
    RADIUS = 80,
    _dragging = false,
}

AFN.MinimapButton = MM

function MM.ApplyAngle(angleDeg)
    if not MM.button or not Minimap then
        return
    end
    local a = tonumber(angleDeg) or 220
    local rad = math.rad(a)
    local x = math.cos(rad) * MM.RADIUS
    local y = math.sin(rad) * MM.RADIUS
    MM.button:ClearAllPoints()
    MM.button:SetPoint("CENTER", Minimap, "CENTER", x, y)
end

local function UpdateAngleFromCursor()
    if not Minimap or type(GetCursorPosition) ~= "function" then
        return
    end
    local mx, my = Minimap:GetCenter()
    if not mx or not my then
        return
    end
    local scale = Minimap:GetEffectiveScale() or 1
    local cx, cy = GetCursorPosition()
    cx = cx / scale
    cy = cy / scale
    local angle = math.deg(math.atan2(cy - my, cx - mx))
    if angle < 0 then
        angle = angle + 360
    end
    local db = AFN.Persistence.GetAccount()
    db.ui.minimapAngle = AFN.Compat.Round(angle)
    MM.ApplyAngle(db.ui.minimapAngle)
end

function MM.Create()
    if MM.button or not Minimap or type(CreateFrame) ~= "function" then
        return MM.button
    end
    local b = CreateFrame("Button", "AzerothFriendNextMinimapBtn", Minimap)
    b:SetWidth(28)
    b:SetHeight(28)
    b:SetFrameStrata("MEDIUM")
    AFN.Theme.ApplyBackdrop(b, { 0.08, 0.14, 0.22, 0.95 }, AFN.Theme.COLORS.accent)

    local lbl = b:CreateFontString(nil, "OVERLAY", AFN.Theme.FONT_SMALL)
    lbl:SetPoint("CENTER", b, "CENTER", 0, 0)
    lbl:SetText(AFN.Theme.HEX.CYAN .. "AF" .. AFN.Theme.HEX.RESET)

    b:RegisterForClicks("LeftButtonUp", "RightButtonUp")
    b:RegisterForDrag("LeftButton")
    b:SetScript("OnDragStart", function()
        MM._dragging = true
        b:SetScript("OnUpdate", function()
            if MM._dragging then
                UpdateAngleFromCursor()
            end
        end)
    end)
    b:SetScript("OnDragStop", function()
        MM._dragging = false
        b:SetScript("OnUpdate", nil)
        UpdateAngleFromCursor()
    end)
    b:SetScript("OnClick", function()
        if arg1 == "RightButton" then
            if AFN.HUD and AFN.HUD.Toggle then
                AFN.HUD.Toggle()
            end
        else
            AFN.ToggleMainWindow()
        end
    end)
    b:SetScript("OnEnter", function()
        if GameTooltip then
            GameTooltip:SetOwner(this, "ANCHOR_LEFT")
            GameTooltip:SetText("Azeroth Friend Next", 0.35, 0.76, 1.0)
            GameTooltip:AddLine("Left-click: Toggle main window", 0.9, 0.9, 0.9)
            GameTooltip:AddLine("Right-click: Toggle compact HUD", 0.9, 0.9, 0.9)
            GameTooltip:AddLine("Drag: Reposition on minimap ring", 0.75, 0.75, 0.75)
            GameTooltip:Show()
        end
    end)
    b:SetScript("OnLeave", function()
        if GameTooltip then
            GameTooltip:Hide()
        end
    end)

    MM.button = b
    local ui = AFN.Persistence.GetAccount().ui
    MM.ApplyAngle(ui.minimapAngle or 220)
    if not ui.showMinimap then
        b:Hide()
    end
    return b
end

AFN.RegisterModule("MinimapButton", {
    Enable = MM.Create,
})
