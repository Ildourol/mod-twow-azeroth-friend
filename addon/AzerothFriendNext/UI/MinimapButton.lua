-- AzerothFriendNext: MinimapButton.lua
-- Classic Blizzard-native circular minimap button matching AzerothEvents/TwowVoice.
-- Uses MiniMap-TrackingBorder + standard Vanilla icon texture.
-- Left-click: toggle main window | Right-click: toggle HUD | Drag: reposition.

local MM = {
    button = nil,
    icon = nil,
    RADIUS = 80,
    _dragging = false,
    _dragged = false,
    ICON_TEX = "Interface\\Icons\\INV_Misc_Book_09",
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
    local scale = (Minimap.GetEffectiveScale and Minimap:GetEffectiveScale()) or (UIParent and UIParent:GetScale()) or 1
    local cx, cy = GetCursorPosition()
    cx = cx / scale
    cy = cy / scale
    local dx = cx - mx
    local dy = cy - my
    if dx == 0 and dy == 0 then
        return
    end
    local angle = math.deg(math.atan2(dy, dx))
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
    b:SetWidth(31)
    b:SetHeight(31)
    b:SetFrameStrata("MEDIUM")
    b:SetFrameLevel(8)
    b:SetHighlightTexture("Interface\\Minimap\\UI-Minimap-ZoomButton-Highlight")

    local icon = b:CreateTexture(nil, "BACKGROUND")
    icon:SetWidth(20)
    icon:SetHeight(20)
    icon:SetPoint("CENTER", b, "CENTER", 0, 1)
    icon:SetTexture(MM.ICON_TEX)
    MM.icon = icon

    local border = b:CreateTexture(nil, "OVERLAY")
    border:SetWidth(53)
    border:SetHeight(53)
    border:SetPoint("TOPLEFT", b, "TOPLEFT", -1, 1)
    border:SetTexture("Interface\\Minimap\\MiniMap-TrackingBorder")

    b:RegisterForClicks("LeftButtonUp", "RightButtonUp")
    b:RegisterForDrag("LeftButton")
    b:SetScript("OnDragStart", function()
        MM._dragging = true
        MM._dragged = true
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
        if MM._dragged then
            MM._dragged = false
            return
        end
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
            GameTooltip:SetText("Azeroth Friend Next", 1.0, 0.82, 0.45)
            GameTooltip:AddLine("Left-click: Toggle main window", 0.92, 0.90, 0.83)
            GameTooltip:AddLine("Right-click: Toggle compact HUD", 0.92, 0.90, 0.83)
            GameTooltip:AddLine("Tip: Target a bot to aim all buttons", 1.0, 0.82, 0.45)
            GameTooltip:AddLine("Drag: Reposition on minimap ring", 0.73, 0.76, 0.80)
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
