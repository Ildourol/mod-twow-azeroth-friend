-- AzerothFriendNext: Features/Adventure.lua (Feature G & L)
-- Quest discovery, bounded hunt controls, dungeon plans, and adventure bookmarks.

local Adventure = { _refs = {} }

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Adventure & Quest Director" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local btns = {
        { label = "Nearby Quests", fn = function()
            local b = AFN.Transport.SanitizeBotName(AFN.Store.GetSelectedBot())
            if b then AFN.Transport.SendDotCommand(".af quests " .. b .. " nearby", "quests_nearby", b, false)
            else AFN.Store.AddNotification("warn", "adventure", AFN.L("ERR_NO_BOT_SELECTED")) end
        end },
        { label = "Accept All", fn = function()
            local b = AFN.Transport.SanitizeBotName(AFN.Store.GetSelectedBot())
            if b then
                AFN.Widgets.Confirm("Accept All Quests", "Order '" .. b .. "' to accept all nearby quests?", function()
                    AFN.Transport.SendDotCommand(".af quests " .. b .. " accept_all", "quests_accept", b, true)
                end)
            else
                AFN.Store.AddNotification("warn", "adventure", AFN.L("ERR_NO_BOT_SELECTED"))
            end
        end },
        { label = "Hunt Status", fn = function()
            local b = AFN.Transport.SanitizeBotName(AFN.Store.GetSelectedBot())
            if b then AFN.Transport.SendDotCommand(".af hunt " .. b .. " status", "hunt_status", b, false)
            else AFN.Store.AddNotification("warn", "adventure", AFN.L("ERR_NO_BOT_SELECTED")) end
        end },
        { label = "Hunt Cancel", fn = function()
            local b = AFN.Transport.SanitizeBotName(AFN.Store.GetSelectedBot())
            if b then AFN.Transport.SendDotCommand(".af hunt " .. b .. " cancel", "hunt_cancel", b, true)
            else AFN.Store.AddNotification("warn", "adventure", AFN.L("ERR_NO_BOT_SELECTED")) end
        end },
        { label = "Dungeon List", fn = function() AFN.Transport.SendDotCommand(".af dungeon list", "dungeon_list", "", false) end },
    }
    local i
    for i = 1, table.getn(btns) do
        local x = btns[i]
        local w = AFN.Widgets.CreateButton(panel, x.label, 122, 24, x.fn)
        w:SetPoint("TOPLEFT", panel, "TOPLEFT", 8 + (i - 1) * 128, -36)
    end

    Adventure._refs.body = AFN.Widgets.CreateTextArea(panel, 668, 356, 8, -72, 21)
end

local function Refresh()
    if not Adventure._refs.body then return end
    local obs = AFN.Store.observed
    local lines = {
        "Current Zone: " .. tostring(obs.zone or "unknown") ..
            (obs.x and obs.y and (" (" .. tostring(obs.x) .. ", " .. tostring(obs.y) .. ")") or " (coords unavailable)"),
        "Optional pfQuest loaded: " .. (AFN.Integrations.IsAvailable("pfQuest") and "YES" or "NO"),
        "Optional pfQuest-turtle loaded: " .. (AFN.Integrations.IsAvailable("pfQuestTurtle") and "YES" or "NO"),
        "",
        "World catalog search: " .. AFN.Theme.HEX.WARN .. "BLOCKED" .. AFN.Theme.HEX.RESET ..
            " (no paginated server NPC/item/quest search endpoint).",
        "",
        AFN.Theme.HEX.CYAN .. "Saved Local Bookmarks" .. AFN.Theme.HEX.RESET,
    }
    local bms = AFN.Persistence.GetChar().bookmarks or {}
    local i
    for i = 1, table.getn(bms) do
        table.insert(lines, "- " .. tostring(bms[i].label) .. " (" .. tostring(bms[i].zone) .. ")")
    end
    Adventure._refs.body:SetLines(lines)
end

AFN.Navigation.RegisterTab("adventure", "Adventure", { build = Build, refresh = Refresh })
