-- AzerothFriendNext: Core/Playbook.lua (V5 Feature D)
-- Tactical playbook & dry-run command rehearsal.
-- Previews exact verified .af commands; aborts on failure; zero auto-retries.

local Playbook = {
    MAX_STEPS = 8,
}

AFN.Playbook = Playbook

function Playbook.Save(name, steps)
    local key = AFN.Compat.Trim(tostring(name or ""))
    if key == "" or string.len(key) > 32 or type(steps) ~= "table" then
        return false, "invalid_playbook"
    end
    local clean = {}
    local i
    for i = 1, table.getn(steps) do
        if i > Playbook.MAX_STEPS then break end
        local s = AFN.Compat.Trim(tostring(steps[i] or ""))
        if not AFN.Compat.StartsWith(s, ".af ") then
            return false, "step_must_start_with_af:" .. tostring(i)
        end
        table.insert(clean, s)
    end
    AFN.Persistence.GetChar().playbooks[key] = clean
    return true, nil
end

function Playbook.Preview(name, botName)
    local steps = AFN.Persistence.GetChar().playbooks[tostring(name or "")]
    if type(steps) ~= "table" then
        return nil, "not_found"
    end
    local resolved = {}
    local i
    for i = 1, table.getn(steps) do
        local cmd, err = AFN.CommandPalette.ResolveCommand(steps[i], botName)
        if not cmd then
            return nil, "step_" .. tostring(i) .. ":" .. tostring(err)
        end
        table.insert(resolved, cmd)
    end
    return resolved, nil
end

-- Executes a playbook. dryRun=true NEVER transmits anything over chat/addon channels.
function Playbook.Execute(name, botName, dryRun)
    local cmds, err = Playbook.Preview(name, botName)
    if not cmds then
        return false, err, {}
    end
    local results = {}
    local i
    for i = 1, table.getn(cmds) do
        local cmd = cmds[i]
        if dryRun then
            table.insert(results, { step = i, cmd = cmd, status = "dry_run_ok" })
            AFN.Store.RecordAction("playbook_dryrun", botName or "", cmd, "dry_run", "local_intent")
        else
            local ok, sendErr = AFN.Transport.SendDotCommand(cmd, "playbook_step", botName or "", true)
            if not ok then
                table.insert(results, { step = i, cmd = cmd, status = "aborted:" .. tostring(sendErr) })
                return false, "aborted_at_step_" .. tostring(i), results
            end
            table.insert(results, { step = i, cmd = cmd, status = "sent_unconfirmed" })
        end
    end
    return true, nil, results
end

function Playbook.List()
    local out = {}
    local k
    for k in pairs(AFN.Persistence.GetChar().playbooks) do
        table.insert(out, k)
    end
    table.sort(out)
    return out
end
