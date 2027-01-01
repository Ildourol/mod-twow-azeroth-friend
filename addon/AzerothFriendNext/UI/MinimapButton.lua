-- AzerothFriendNext: MinimapButton.lua
-- Compact movable minimap launcher (Left-click: toggle main, Right-click: HUD).

local MM = {
    button = nil,
}

AFN.MinimapButton = MM

function MM.Create()
    if MM.button or not Minimap or type(CreateFrame) ~= "function" then
        return MM.button
    end
    local b = CreateFrame("Button", "AzerothFriendNextMinimapBtn", Minimap)
    b:SetWidth(28)
    b:SetHeight(28)
    b:SetFrameStrata("MEDIUM")
    b:SetPoint("TOPLEFT", Minimap, "TOPLEFT", 2, -2)
    AFN.Theme.ApplyBackdrop(b, { 0.08, 0.14, 0.22, 0.95 }, AFN.Theme.COLORS.accent)

    local lbl = b:CreateFontString(nil, "OVERLAY", AFN.Theme.FONT_SMALL)
    lbl:SetPoint("CENTER", b, "CENTER", 0, 0)
    lbl:SetText(AFN.Theme.HEX.CYAN .. "AF" .. AFN.Theme.HEX.RESET)

    b:RegisterForClicks("LeftButtonUp", "RightButtonUp")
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
            GameTooltip:Show()
        end
    end)
    b:SetScript("OnLeave", function()
        if GameTooltip then
            GameTooltip:Hide()
        end
    end)

    MM.button = b
    if not AFN.Persistence.GetAccount().ui.showMinimap then
        b:Hide()
    end
    return b
end

AFN.RegisterModule("MinimapButton", {
    Enable = MM.Create,
})
