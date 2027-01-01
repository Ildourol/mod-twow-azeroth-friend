-- AzerothFriendNext: WindowManager.lua
-- Main movable/resizable window shell with Escape handling, lock/reset, and scale.

local WM = {
    frame = nil,
    header = nil,
    sidebar = nil,
    content = nil,
    statusText = nil,
    selectedText = nil,
    DEFAULT_W = 840,
    DEFAULT_H = 540,
}

AFN.WindowManager = WM

function WM.ApplyAppearance()
    if not WM.frame then
        return
    end
    local db = AFN.Persistence.GetAccount()
    WM.frame:SetScale(AFN.Compat.Clamp(db.ui.scale or 1.0, 0.7, 1.5))
    WM.frame:SetAlpha(AFN.Compat.Clamp(db.ui.alpha or 0.95, 0.5, 1.0))
    AFN.Theme.ApplyBackdrop(WM.frame, AFN.Theme.COLORS.bg, nil)
    if db.ui.locked then
        WM.frame:SetMovable(false)
    else
        WM.frame:SetMovable(true)
    end
end

function WM.ResetPosition()
    if not WM.frame then
        return
    end
    WM.frame:ClearAllPoints()
    WM.frame:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
    local db = AFN.Persistence.GetAccount()
    db.ui.windowPos = nil
    db.ui.scale = 1.0
    db.ui.alpha = 0.95
    WM.ApplyAppearance()
    AFN.Print("Window position and scale reset.")
end

function WM.UpdateHeader()
    if not WM.statusText or not WM.selectedText then
        return
    end
    local conn = AFN.Store.server.connectionState or "disconnected"
    local hex = AFN.Theme.StatusColorHex(conn)
    WM.statusText:SetText("Status: " .. hex .. conn .. AFN.Theme.HEX.RESET ..
        " | Sync: " .. tostring(AFN.Store.server.lastSyncText or "never"))
    local bot = AFN.Store.GetSelectedBot() or "None"
    WM.selectedText:SetText("Companion: " .. AFN.Theme.HEX.GOLD .. AFN.Compat.EscapeSingleLine(bot, 28) .. AFN.Theme.HEX.RESET)
end

function WM.EnsureMainWindow()
    if WM.frame or type(CreateFrame) ~= "function" then
        return WM.frame
    end
    local f = CreateFrame("Frame", "AzerothFriendNextMainFrame", UIParent)
    f:SetWidth(WM.DEFAULT_W)
    f:SetHeight(WM.DEFAULT_H)
    f:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
    f:SetFrameStrata("HIGH")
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
            AFN.Persistence.GetAccount().ui.windowPos = {
                point = point,
                relPoint = relPoint or point,
                x = x or 0,
                y = y or 0,
            }
        end
    end)
    f:Hide()
    AFN.Theme.ApplyBackdrop(f, AFN.Theme.COLORS.bg, AFN.Theme.COLORS.border)

    -- Register for Escape key close without stealing normal game keys.
    if type(UISpecialFrames) == "table" then
        table.insert(UISpecialFrames, "AzerothFriendNextMainFrame")
    end

    -- Top Header Bar
    local hdr = CreateFrame("Frame", nil, f)
    hdr:SetPoint("TOPLEFT", f, "TOPLEFT", 6, -6)
    hdr:SetPoint("TOPRIGHT", f, "TOPRIGHT", -6, -6)
    hdr:SetHeight(42)
    AFN.Theme.ApplyBackdrop(hdr, AFN.Theme.COLORS.panel, AFN.Theme.COLORS.border)
    WM.header = hdr

    AFN.Widgets.CreateLabel(hdr, AFN.Theme.FONT_TITLE,
        AFN.Theme.HEX.CYAN .. "Azeroth Friend Next" .. AFN.Theme.HEX.RESET ..
        AFN.Theme.HEX.MUTED .. "  v" .. AFN.VERSION .. AFN.Theme.HEX.RESET,
        "TOPLEFT", hdr, "TOPLEFT", 10, -8)

    WM.statusText = AFN.Widgets.CreateLabel(hdr, AFN.Theme.FONT_SMALL, "Status: disconnected", "BOTTOMLEFT", hdr, "BOTTOMLEFT", 10, 5)
    WM.selectedText = AFN.Widgets.CreateLabel(hdr, AFN.Theme.FONT_SMALL, "Companion: None", "BOTTOMRIGHT", hdr, "BOTTOMRIGHT", -165, 5)

    local btnClose = AFN.Widgets.CreateButton(hdr, "X", 26, 22, function()
        WM.frame:Hide()
    end, "Close window (Esc)")
    btnClose:SetPoint("TOPRIGHT", hdr, "TOPRIGHT", -8, -10)

    local btnRefresh = AFN.Widgets.CreateButton(hdr, "Refresh", 62, 22, function()
        AFN.Transport.RequestRoster()
        if AFN.Store.GetSelectedBot() then
            AFN.Transport.RequestBrain()
        end
    end, "Send read-only roster and brain sync requests")
    btnRefresh:SetPoint("RIGHT", btnClose, "LEFT", -6, 0)

    local btnStop = AFN.Widgets.CreateButton(hdr, "Stop", 50, 22, function()
        AFN.Transport.QuickAction("stop")
    end, "Emergency stop authorized AI actions for selected companion")
    btnStop:SetPoint("RIGHT", btnRefresh, "LEFT", -6, 0)

    -- Left Sidebar
    local sb = CreateFrame("Frame", nil, f)
    sb:SetPoint("TOPLEFT", hdr, "BOTTOMLEFT", 0, -6)
    sb:SetPoint("BOTTOMLEFT", f, "BOTTOMLEFT", 6, 6)
    sb:SetWidth(132)
    AFN.Theme.ApplyBackdrop(sb, AFN.Theme.COLORS.panel, AFN.Theme.COLORS.border)
    WM.sidebar = sb

    -- Main Content Area
    local content = CreateFrame("Frame", nil, f)
    content:SetPoint("TOPLEFT", sb, "TOPRIGHT", 6, 0)
    content:SetPoint("BOTTOMRIGHT", f, "BOTTOMRIGHT", -6, 6)
    AFN.Theme.ApplyBackdrop(content, AFN.Theme.COLORS.panel, AFN.Theme.COLORS.border)
    WM.content = content

    WM.frame = f
    local pos = AFN.Persistence.GetAccount().ui.windowPos
    if type(pos) == "table" and pos.point then
        f:ClearAllPoints()
        f:SetPoint(pos.point, UIParent, pos.relPoint or pos.point, pos.x or 0, pos.y or 0)
    end
    WM.ApplyAppearance()
    if AFN.Navigation and AFN.Navigation.Build then
        AFN.Navigation.Build(sb, content)
    end
    WM.UpdateHeader()
    return f
end

function AFN.ShowMainWindow(tabKey)
    local f = WM.EnsureMainWindow()
    if not f then
        return
    end
    f:Show()
    if tabKey and AFN.Navigation then
        AFN.Navigation.SelectTab(tabKey)
    elseif AFN.Navigation then
        AFN.Navigation.RefreshActive()
    end
    WM.UpdateHeader()
end

function AFN.ToggleMainWindow()
    local f = WM.EnsureMainWindow()
    if not f then
        return
    end
    if f:IsShown() then
        f:Hide()
    else
        AFN.ShowMainWindow()
    end
end
