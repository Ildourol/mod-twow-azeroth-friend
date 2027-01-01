-- AzerothFriendNext: Permissions.lua
-- Client-side UX permission guards (NOT a server security boundary).
-- Server enforces authoritative ownership & GM/developer access.

local Permissions = {
    APPROVAL_REQUIRED = {
        spend_gold = true,
        trade = true,
        destroy_item = true,
        change_talents = true,
        leave_group = true,
        enter_instance = true,
        mail_item = true,
        delete_memory = true,
        reset_profile = true,
    },
}

AFN.Permissions = Permissions

function Permissions.IsDeveloper()
    -- Conservative client-side hint only; server always validates security level.
    local charCfg = AFN.Persistence and AFN.Persistence.GetChar() or nil
    if charCfg and charCfg.developerHint == true then
        return true
    end
    return false
end

function Permissions.CanControlBot(botRecord)
    if not botRecord then
        return false, AFN.L("ERR_NO_BOT_SELECTED", "No companion selected.")
    end
    if botRecord.owned == true or botRecord.claimed == true then
        return true, nil
    end
    if Permissions.IsDeveloper() then
        return true, nil
    end
    return false, AFN.L("ERR_NOT_OWNED", "Ownership not verified. Unsafe controls disabled.")
end

function Permissions.RequiresApproval(actionKind)
    if not actionKind then
        return false
    end
    return Permissions.APPROVAL_REQUIRED[tostring(actionKind)] == true
end

function Permissions.CanRunAdminView()
    return Permissions.IsDeveloper()
end
