-- AzerothFriendNext: Features/Personality.lua (Feature D & K)
-- Living Brain Inspector: autonomy 0..4, mood, personality, needs, ambitions,
-- peer-isolated relationships, tactical learning, drives, and diary.

local Personality = { _refs = {}, _autoSyncAt = {} }

local AUTONOMY = {
    { num = 0, label = "0 Manual" },
    { num = 1, label = "1 Assisted" },
    { num = 2, label = "2 Semi" },
    { num = 3, label = "3 Auto" },
    { num = 4, label = "4 Living" },
}

local function MaybeAutoSync()
    local bot = AFN.Transport.ResolveTargetBot()
    if not bot then return end
    local now = AFN.Compat.Now()
    local last = Personality._autoSyncAt[bot] or 0
    if now == 0 or (now - last) >= 20 then
        Personality._autoSyncAt[bot] = now
        AFN.Transport.RequestBrain(bot)
    end
end

local function Build(panel)
    AFN.Widgets.CreateLabel(panel, AFN.Theme.FONT_TITLE, AFN.Theme.HEX.GOLD .. "Living Brain Inspector" .. AFN.Theme.HEX.RESET, "TOPLEFT", panel, "TOPLEFT", 8, -8)

    local i
    for i = 1, table.getn(AUTONOMY) do
        local a = AUTONOMY[i]
        local b = AFN.Widgets.CreateButton(panel, a.label, 76, 22, function()
            AFN.Transport.SetAutonomyLevel(nil, a.num)
        end, "Set autonomy level " .. tostring(a.num) .. " (.af aimmo autonomy <target/bot> " .. tostring(a.num) .. ")")
        b:SetPoint("TOPLEFT", panel, "TOPLEFT", 8 + (i - 1) * 80, -36)
    end

    local btnBrain = AFN.Widgets.CreateButton(panel, "Sync Brain", 82, 22, function()
        AFN.Transport.RequestBrain()
    end, ".af aimmo brain <target/bot>")
    btnBrain:SetPoint("TOPLEFT", panel, "TOPLEFT", 418, -36)

    local btnRel = AFN.Widgets.CreateButton(panel, "Relations", 76, 22, function()
        AFN.Transport.RequestRelationships()
    end, ".af aimmo relationship <target/bot>")
    btnRel:SetPoint("LEFT", btnBrain, "RIGHT", 6, 0)

    local btnDiary = AFN.Widgets.CreateButton(panel, "Diary", 66, 22, function()
        AFN.Transport.RequestDiary()
    end, ".af aimmo diary <target/bot>")
    btnDiary:SetPoint("LEFT", btnRel, "RIGHT", 6, 0)

    Personality._refs.brain = AFN.Widgets.CreateTextArea(panel, 330, 174, 8, -68, 11)
    Personality._refs.pers = AFN.Widgets.CreateTextArea(panel, 330, 174, 346, -68, 11)
    Personality._refs.rel = AFN.Widgets.CreateTextArea(panel, 330, 184, 8, -252, 11)
    Personality._refs.learn = AFN.Widgets.CreateTextArea(panel, 330, 184, 346, -252, 11)
end

local function Refresh()
    if not Personality._refs.brain then return end
    local srv = AFN.Store.server
    local br = srv.brain or {}
    local needs = srv.needs or {}
    local bot = AFN.Transport.ResolveTargetBot()
    if bot and (not br.autonomy or br.autonomy == "unknown") then
        MaybeAutoSync()
    end

    Personality._refs.brain:SetLines({
        AFN.Theme.HEX.CYAN .. "State (Server) - " .. tostring(bot or "none") .. AFN.Theme.HEX.RESET,
        "Autonomy: " .. tostring(br.autonomy or "not synced"),
        "Mood: " .. tostring(br.mood or "neutral") .. "  |  Conf: " .. tostring(br.conf or "0") .. "%",
        "Intention: " .. tostring(br.intention or "none"),
        "Activity: " .. tostring(br.activity or "idle"),
        "Reason: " .. tostring(br.reason or "none"),
        AFN.Theme.HEX.GOLD .. "Needs" .. AFN.Theme.HEX.RESET,
        "Safety=" .. tostring(needs.safety or "-") .. " Rest=" .. tostring(needs.rest or "-") .. " Recover=" .. tostring(needs.recover or "-"),
        "Repair=" .. tostring(needs.repair or "-") .. " Prog=" .. tostring(needs.prog or "-") .. " Explore=" .. tostring(needs.explore or "-") .. " Social=" .. tostring(needs.social or "-"),
    })

    local p = srv.personality or {}
    local dr = srv.drives or {}
    Personality._refs.pers:SetLines({
        AFN.Theme.HEX.CYAN .. "Personality & Ambitions" .. AFN.Theme.HEX.RESET,
        "Courage=" .. tostring(p.courage or "-") .. " Curiosity=" .. tostring(p.curiosity or "-") .. " Social=" .. tostring(p.social or "-"),
        "Loyalty=" .. tostring(p.loyalty or "-") .. " Caution=" .. tostring(p.caution or "-") .. " Ambition=" .. tostring(p.ambition or "-"),
        "Discipline=" .. tostring(p.discipline or "-") .. " Explore=" .. tostring(p.explore or "-") .. " Risk=" .. tostring(p.risk or "-"),
        AFN.Theme.HEX.GOLD .. "Active Ambitions: " .. tostring(table.getn(srv.ambitions or {})) .. AFN.Theme.HEX.RESET,
        (srv.ambitions and srv.ambitions[1]) and (tostring(srv.ambitions[1].status) .. " [" .. tostring(srv.ambitions[1].pct) .. "%] " .. tostring(srv.ambitions[1].title)) or "(click Sync Brain to load)",
        (srv.ambitions and srv.ambitions[2]) and (tostring(srv.ambitions[2].status) .. " [" .. tostring(srv.ambitions[2].pct) .. "%] " .. tostring(srv.ambitions[2].title)) or "",
        dr.mood and ("Drives mood=" .. tostring(dr.mood)) or "",
    })

    local relLines = { AFN.Theme.HEX.CYAN .. "Relationships (REL|)" .. AFN.Theme.HEX.RESET }
    local i
    local rels = srv.relationships or {}
    if table.getn(rels) == 0 then
        table.insert(relLines, "(none synced - click Relations)")
    else
        for i = 1, table.getn(rels) do
            local r = rels[i]
            table.insert(relLines, "Peer " .. tostring(r.peer) .. " (" .. tostring(r.kind) .. ") fam=" .. tostring(r.fam) .. "% trust=" .. tostring(r.trust) .. "% friend=" .. tostring(r.friend) .. "%")
        end
    end
    Personality._refs.rel:SetLines(relLines)

    local lrnLines = { AFN.Theme.HEX.CYAN .. "Tactical Learning & Diary" .. AFN.Theme.HEX.RESET }
    local lrn = srv.learning or {}
    for i = 1, table.getn(lrn) do
        local l = lrn[i]
        table.insert(lrnLines, tostring(l.ctx) .. " ok=" .. tostring(l.ok) .. " fail=" .. tostring(l.fail) .. " conf=" .. tostring(l.conf) .. "% cd=" .. tostring(l.cd))
    end
    local diary = srv.diary or {}
    if table.getn(diary) > 0 then
        table.insert(lrnLines, AFN.Theme.HEX.GOLD .. "Diary (" .. tostring(table.getn(diary)) .. ")" .. AFN.Theme.HEX.RESET)
        for i = 1, table.getn(diary) do
            if i > 4 then break end
            table.insert(lrnLines, "[" .. tostring(diary[i].mood or "-") .. "] " .. tostring(diary[i].title or ""))
        end
    elseif table.getn(lrn) == 0 then
        table.insert(lrnLines, "(click Sync Brain or Diary)")
    end
    Personality._refs.learn:SetLines(lrnLines)
end

AFN.Navigation.RegisterTab("personality", "Brain", { build = Build, refresh = Refresh })
