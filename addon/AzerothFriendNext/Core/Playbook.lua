-- AzerothFriendNext: Core/Playbook.lua (V6 3.2 Safety Hardening)
-- Verified subcommand allowlist (no prefix-only .af validation), canonical
-- bot-name/selector sanitization, explicit dry-run mode (zero traffic),
-- confirmation gate for mutations, and emergency-stop integration.

local Playbook = {
    MAX_STEPS = 8,
    ALLOWLIST_VERBS = {
        bot = "mutation",
        order = "mutation",
        cancel = "mutation",
        party_ready = "read",
        survey = "read",
        quests = "mutation",
        hunt = "mutation",
        dungeon = "mutation",
        lft = "mutation",
        gear = "read",
        bags = "read",
        craftlist = "read",
        choices = "read",
        suggest = "read",
        inspect = "read",
        bots = "read",
        catalog = "read",
        aimmo = "restricted", -- checked further below: only player read subcommands
    },
    ALLOWED_AIMMO_READ = {
        brain = true,
        relationship = true,
        diary = true,
        bot = true,
    },
}

AFN.Playbook = Playbook

function Playbook.ValidateStep(rawStep)
    local s = AFN.Compat.Trim(tostring(rawStep or ""))
    if not AFN.Compat.StartsWith(s, ".af ") then
        return false, "must_start_with_af", "blocked"
    end
    if string.len(s) > 200 or string.find(s, "[\r\n%z;|]") then
        return false, "invalid_chars_or_length", "blocked"
    end
    local parts = AFN.Compat.Split(s, " ")
    local verb = string.lower(tostring(parts[2] or ""))
    local cls = Playbook.ALLOWLIST_VERBS[verb]
    if not cls then
        return false, "verb_not_allowlisted:" .. verb, "blocked"
    end
    if verb == "aimmo" then
        local sub = string.lower(tostring(parts[3] or ""))
        if not Playbook.ALLOWED_AIMMO_READ[sub] then
            return false, "aimmo_subcommand_blocked:" .. sub, "blocked"
        end
        return true, nil, "read"
    end
    return true, nil, cls
end

function Playbook.Save(name, steps)
    local key = AFN.Compat.Trim(tostring(name or ""))
    if key == "" or string.len(key) > 32 or type(steps) ~= "table" then
        return false, "invalid_playbook"
    end
    local clean = {}
    local i
    for i = 1, table.getn(steps) do
        if i > Playbook.MAX_STEPS then
            return false, "too_many_steps"
        end
        local ok, reason = Playbook.ValidateStep(steps[i])
        if not ok then
            return false, "step_" .. tostring(i) .. ":" .. tostring(reason)
        end
        table.insert(clean, AFN.Compat.Trim(tostring(steps[i])))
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
        local ok, vErr, cls = Playbook.ValidateStep(steps[i])
        if not ok then
            return nil, "step_" .. tostring(i) .. ":" .. tostring(vErr)
        end
        local cmd, rErr = AFN.CommandPalette.ResolveCommand(steps[i], botName)
        if not cmd then
            return nil, "step_" .. tostring(i) .. ":" .. tostring(rErr)
        end
        table.insert(resolved, { cmd = cmd, kind = cls })
    end
    return resolved, nil
end

-- Executes a playbook.
-- dryRun=true NEVER transmits.
-- Non-dryRun mutations require opts.confirmed == true (explicit user approval).
function Playbook.Execute(name, botName, dryRun, opts)
    opts = opts or {}
    local resolved, err = Playbook.Preview(name, botName)
    if not resolved then
        return false, err, {}
    end
    local hasMutation = false
    local i
    for i = 1, table.getn(resolved) do
        if resolved[i].kind == "mutation" then
            hasMutation = true
        end
    end
    if (not dryRun) and hasMutation and opts.confirmed ~= true then
        return false, "confirmation_required", {}
    end

    local results = {}
    for i = 1, table.getn(resolved) do
        local step = resolved[i]
        if dryRun then
            table.insert(results, { step = i, cmd = step.cmd, status = "dry_run_ok", kind = step.kind })
            AFN.Store.RecordAction("playbook_dryrun", botName or "", step.cmd, "dry_run", "local_intent")
        else
            local ok, sendErr = AFN.Transport.SendDotCommand(step.cmd, "playbook_step", botName or "", step.kind == "mutation")
            if not ok then
                table.insert(results, { step = i, cmd = step.cmd, status = "aborted:" .. tostring(sendErr) })
                return false, "aborted_at_step_" .. tostring(i), results
            end
            table.insert(results, { step = i, cmd = step.cmd, status = "sent_unconfirmed", kind = step.kind })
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
