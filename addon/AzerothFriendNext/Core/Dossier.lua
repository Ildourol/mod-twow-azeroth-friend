-- AzerothFriendNext: Core/Dossier.lua (V5 Feature A)
-- Unified companion dossier: local tags, favorites, notes, recents, and
-- side-by-side comparison. Strictly separated from server-authoritative AI memory.

local Dossier = {
    MAX_RECENTS = 10,
}

AFN.Dossier = Dossier

function Dossier.SetNote(botName, text)
    local name = AFN.Transport.SanitizeBotName(botName)
    if not name then return false, "invalid_bot_name" end
    local cdb = AFN.Persistence.GetChar()
    cdb.dossierNotes[name] = AFN.Compat.EscapeSingleLine(text, 240)
    AFN.Store.MarkDirty("dossier")
    return true, nil
end

function Dossier.GetNote(botName)
    local cdb = AFN.Persistence.GetChar()
    return cdb.dossierNotes[tostring(botName or "")] or ""
end

function Dossier.SetTag(botName, tag)
    local name = AFN.Transport.SanitizeBotName(botName)
    if not name then return false, "invalid_bot_name" end
    local cdb = AFN.Persistence.GetChar()
    cdb.dossierTags[name] = AFN.Compat.EscapeSingleLine(AFN.Compat.Trim(tag), 24)
    AFN.Store.MarkDirty("dossier")
    return true, nil
end

function Dossier.GetTag(botName)
    local cdb = AFN.Persistence.GetChar()
    return cdb.dossierTags[tostring(botName or "")] or ""
end

function Dossier.ToggleFavorite(botName)
    local name = AFN.Transport.SanitizeBotName(botName)
    if not name then return false end
    local cdb = AFN.Persistence.GetChar()
    cdb.favorites[name] = (not cdb.favorites[name]) or nil
    AFN.Store.MarkDirty("dossier")
    return cdb.favorites[name] == true
end

function Dossier.IsFavorite(botName)
    local cdb = AFN.Persistence.GetChar()
    return cdb.favorites[tostring(botName or "")] == true
end

function Dossier.TouchRecent(botName)
    local name = AFN.Transport.SanitizeBotName(botName)
    if not name then return end
    local cdb = AFN.Persistence.GetChar()
    local list = cdb.recentCompanions
    local i
    for i = table.getn(list), 1, -1 do
        if list[i] == name then
            table.remove(list, i)
        end
    end
    table.insert(list, 1, name)
    while table.getn(list) > Dossier.MAX_RECENTS do
        table.remove(list)
    end
end

function Dossier.Compare(botA, botB)
    local a = AFN.Store.server.bots[tostring(botA or "")]
    local b = AFN.Store.server.bots[tostring(botB or "")]
    return {
        { field = "Name", a = a and a.name or "unknown", b = b and b.name or "unknown" },
        { field = "Class", a = a and a.class or "unknown", b = b and b.class or "unknown" },
        { field = "Level", a = a and tostring(a.level or "unknown") or "unknown", b = b and tostring(b.level or "unknown") or "unknown" },
        { field = "Online", a = a and (a.online and "yes" or "no") or "unknown", b = b and (b.online and "yes" or "no") or "unknown" },
        { field = "Activity", a = a and tostring(a.activity or "unknown") or "unknown", b = b and tostring(b.activity or "unknown") or "unknown" },
        { field = "Autonomy", a = a and tostring(a.autonomy or "unknown") or "unknown", b = b and tostring(b.autonomy or "unknown") or "unknown" },
        { field = "Local Tag", a = Dossier.GetTag(botA), b = Dossier.GetTag(botB) },
    }
end
