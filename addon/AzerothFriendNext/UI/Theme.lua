-- AzerothFriendNext: Theme.lua
-- Game-native Blizzard UI design tokens matching AzerothEvents, AzerothVoices,
-- and TwowVoice (Turtle WoW 1.18.1 / Vanilla Interface 11200).

local Theme = {
    DIALOG_BACKDROP = {
        bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background",
        edgeFile = "Interface\\DialogFrame\\UI-DialogBox-Border",
        tile = true,
        tileSize = 32,
        edgeSize = 32,
        insets = { left = 9, right = 9, top = 9, bottom = 9 },
    },
    BACKDROP = {
        bgFile = "Interface\\Tooltips\\UI-Tooltip-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile = true,
        tileSize = 8,
        edgeSize = 12,
        insets = { left = 3, right = 3, top = 3, bottom = 3 },
    },
    COLORS = {
        bg = { 0.08, 0.07, 0.06, 0.96 },
        panel = { 0.06, 0.06, 0.07, 0.78 },
        card = { 0.04, 0.04, 0.05, 0.85 },
        border = { 0.58, 0.50, 0.34, 0.95 },
        borderMuted = { 0.45, 0.45, 0.45, 0.90 },
        accent = { 1.00, 0.82, 0.45, 1.00 },
        gold = { 1.00, 0.82, 0.45, 1.00 },
        ok = { 0.53, 0.86, 0.49, 1.00 },
        warn = { 1.00, 0.78, 0.28, 1.00 },
        err = { 1.00, 0.44, 0.41, 1.00 },
        muted = { 0.73, 0.76, 0.80, 1.00 },
        text = { 0.92, 0.90, 0.83, 1.00 },
    },
    HEX = {
        CYAN = "|cffffd166",
        GOLD = "|cffffd173",
        OK = "|cff87db7d",
        WARN = "|cffffc747",
        ERR = "|cffff7069",
        MUTED = "|cffbac2cc",
        WHITE = "|cfff0ebe1",
        RESET = "|r",
    },
    FONT_TITLE = "GameFontNormalLarge",
    FONT_HEAD = "GameFontNormal",
    FONT_BODY = "GameFontHighlightSmall",
    FONT_SMALL = "GameFontNormalSmall",
}

AFN.Theme = Theme

function Theme.ApplyDialogBackdrop(frame)
    if not frame or not frame.SetBackdrop then
        return
    end
    frame:SetBackdrop(Theme.DIALOG_BACKDROP)
end

function Theme.ApplyBackdrop(frame, bgColor, borderColor)
    if not frame or not frame.SetBackdrop then
        return
    end
    local highContrast = false
    if AFN.Persistence and AFN.Persistence.GetAccount then
        highContrast = AFN.Persistence.GetAccount().ui.highContrast == true
    end
    local bg = bgColor or Theme.COLORS.panel
    local bd = borderColor or (highContrast and Theme.COLORS.gold or Theme.COLORS.borderMuted)
    frame:SetBackdrop(Theme.BACKDROP)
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
