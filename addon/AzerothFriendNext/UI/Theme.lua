-- AzerothFriendNext: Theme.lua
-- Centralized game-native visual design tokens (dark slate + warm gold accents).

local Theme = {
    BACKDROP = {
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true,
        tileSize = 16,
        edgeSize = 12,
        insets = { left = 3, right = 3, top = 3, bottom = 3 },
    },
    FLAT_BACKDROP = {
        bgFile = "Interface\\Buttons\\WHITE8X8",
        edgeFile = "Interface\\Buttons\\WHITE8X8",
        edgeSize = 1,
    },
    COLORS = {
        bg = { 0.06, 0.08, 0.11, 0.94 },
        panel = { 0.09, 0.12, 0.16, 0.92 },
        card = { 0.12, 0.15, 0.21, 0.90 },
        border = { 0.34, 0.38, 0.46, 0.95 },
        accent = { 0.35, 0.76, 1.00, 1.00 },
        gold = { 0.95, 0.78, 0.32, 1.00 },
        ok = { 0.32, 0.85, 0.48, 1.00 },
        warn = { 0.96, 0.74, 0.24, 1.00 },
        err = { 0.94, 0.35, 0.35, 1.00 },
        muted = { 0.62, 0.67, 0.74, 1.00 },
        text = { 0.93, 0.95, 0.97, 1.00 },
    },
    HEX = {
        CYAN = "|cff59c3ff",
        GOLD = "|cfff2c752",
        OK = "|cff52d97a",
        WARN = "|cfff5bd3d",
        ERR = "|cfff05959",
        MUTED = "|cff9eaabd",
        WHITE = "|cffffffff",
        RESET = "|r",
    },
    FONT_TITLE = "GameFontNormalLarge",
    FONT_HEAD = "GameFontNormal",
    FONT_BODY = "GameFontHighlightSmall",
    FONT_SMALL = "GameFontNormalSmall",
}

AFN.Theme = Theme

function Theme.ApplyBackdrop(frame, bgColor, borderColor)
    if not frame or not frame.SetBackdrop then
        return
    end
    local highContrast = false
    if AFN.Persistence and AFN.Persistence.GetAccount then
        highContrast = AFN.Persistence.GetAccount().ui.highContrast == true
    end
    local bg = bgColor or Theme.COLORS.bg
    local bd = borderColor or (highContrast and Theme.COLORS.gold or Theme.COLORS.border)
    frame:SetBackdrop(Theme.FLAT_BACKDROP)
    frame:SetBackdropColor(bg[1], bg[2], bg[3], bg[4])
    frame:SetBackdropBorderColor(bd[1], bd[2], bd[3], bd[4])
end

function Theme.StatusColorHex(status)
    local s = string.lower(tostring(status or ""))
    if s == "connected" or s == "ok" or s == "online" or s == "active" or s == "confirmed" then
        return Theme.HEX.OK
    elseif s == "degraded" or s == "warn" or s == "stale" or s == "sent_unconfirmed" or s == "pending" then
        return Theme.HEX.WARN
    elseif s == "error" or s == "disconnected" or s == "blocked" or s == "failed" then
        return Theme.HEX.ERR
    end
    return Theme.HEX.MUTED
end
