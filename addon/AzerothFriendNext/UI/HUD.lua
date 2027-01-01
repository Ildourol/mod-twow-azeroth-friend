-- AzerothFriendNext: HUD.lua
-- Optional compact movable companion HUD with quick commands.

local HUD = {
    frame = nil,
    nameText = nil,
    infoText = nil,
}

AFN.HUD = HUD

function HUD.Ensure()
    if HUD.frame or type(CreateFrame) ~= "function" then
        return HUD.frame
    end
    local f = CreateFrame("Frame", "AzerothFriendNextHudFrame", UIParent)
    f:SetWidth(252)
    f:SetHeight(78)
    f:SetPoint("TOP", UIParent, "TOP", 0, -90)
    f:SetMovable(true)
    f:EnableMouse(true)
    f:RegisterForDrag("LeftButton")
    f:SetScript("OnDragStart", function()
        if not AFN.Persistence.GetAccount().ui.locked then
            this:StartMoving()
        end
    end)
    f:SetScript("OnDragStop", function()
        this:StopMovingOrSizing()
        local point, _, relPoint, x, y = this:GetPoint(1)
        if point then
            AFN.Persistence.GetAccount().ui.hudPos = {
                point = point,
                relPoint = relPoint or point,
                x = x or 0,
                y = y or 0,
            }
        end
    end)
    AFN.Theme.ApplyBackdrop(f, AFN.Theme.COLORS.bg, AFN.Theme.COLORS.accent)

    HUD.nameText = AFN.Widgets.CreateLabel(f, AFN.Theme.FONT_HEAD, "No Companion", "TOPLEFT", f, "TOPLEFT", 8, -6, 194)
    HUD.infoText = AFN.Widgets.CreateLabel(f, AFN.Theme.FONT_SMALL, "Status: disconnected", "TOPLEFT", f, "TOPLEFT", 8, -24, 194)

    local b0 = AFN.Widgets.CreateButton(f, "Claim", 44, 20, function() AFN.Transport.QuickAction("claim") end, "Claim targeted/selected bot")
    b0:SetPoint("BOTTOMLEFT", f, "BOTTOMLEFT", 6, 6)
    local b1 = AFN.Widgets.CreateButton(f, "Follow", 46, 20, function() AFN.Transport.QuickAction("follow") end)
    b1:SetPoint("LEFT", b0, "RIGHT", 3, 0)
    local b2 = AFN.Widgets.CreateButton(f, "Stay", 40, 20, function() AFN.Transport.QuickAction("stay") end)
    b2:SetPoint("LEFT", b1, "RIGHT", 3, 0)
    local b3 = AFN.Widgets.CreateButton(f, "Regroup", 54, 20, function() AFN.Transport.QuickAction("regroup") end)
    b3:SetPoint("LEFT", b2, "RIGHT", 3, 0)
    local b4 = AFN.Widgets.CreateButton(f, "Stop", 42, 20, function() AFN.Transport.QuickAction("stop") end)
    b4:SetPoint("LEFT", b3, "RIGHT", 3, 0)

    f:Hide()
    local pos = AFN.Persistence.GetAccount().ui.hudPos
    if type(pos) == "table" and pos.point then
        f:ClearAllPoints()
        f:SetPoint(pos.point, UIParent, pos.relPoint or pos.point, pos.x or 0, pos.y or 0)
    end
    HUD.frame = f
    return f
end

function HUD.Refresh()
    if not HUD.frame or not HUD.frame:IsShown() then
        return
    end
    local bot, src = AFN.Transport.ResolveTargetBot()
    local tag = (src == "target") and " (T)" or ""
    local br = AFN.Store.server.brain or {}
    HUD.nameText:SetText(AFN.Theme.HEX.GOLD .. AFN.Compat.EscapeSingleLine(bot or "None", 20) .. AFN.Theme.HEX.RESET .. AFN.Theme.HEX.MUTED .. tag .. AFN.Theme.HEX.RESET)
    HUD.infoText:SetText(tostring(br.activity or "idle") .. " | " .. tostring(br.autonomy or "unknown") .. " | " .. tostring(br.mood or "neutral"))
end

function HUD.Toggle()
    local f = HUD.Ensure()
    if not f then
        return
    end
    local db = AFN.Persistence.GetAccount()
    if f:IsShown() then
        f:Hide()
        db.ui.showHud = false
    else
        f:Show()
        db.ui.showHud = true
        HUD.Refresh()
    end
end
