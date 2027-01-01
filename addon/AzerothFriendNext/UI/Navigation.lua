-- AzerothFriendNext: Navigation.lua
-- Lazy sidebar tab registry (builds & refreshes only the active visible tab).

local Nav = {
    _tabs = {},
    _order = {},
    _buttons = {},
    _panels = {},
    _activeKey = nil,
}

AFN.Navigation = Nav

function Nav.RegisterTab(key, label, def)
    if not Nav._tabs[key] then
        table.insert(Nav._order, key)
    end
    Nav._tabs[key] = {
        key = key,
        label = label or key,
        build = def and def.build or nil,
        refresh = def and def.refresh or nil,
        built = false,
    }
end

function Nav.Build(sidebar, content)
    local i
    for i = 1, table.getn(Nav._order) do
        local key = Nav._order[i]
        local tab = Nav._tabs[key]
        local btn = AFN.Widgets.CreateButton(sidebar, tab.label, 120, 22, function()
            Nav.SelectTab(key)
        end)
        btn:SetPoint("TOPLEFT", sidebar, "TOPLEFT", 6, -6 - (i - 1) * 25)
        Nav._buttons[key] = btn

        local panel = CreateFrame("Frame", nil, content)
        panel:SetPoint("TOPLEFT", content, "TOPLEFT", 6, -6)
        panel:SetPoint("BOTTOMRIGHT", content, "BOTTOMRIGHT", -6, 6)
        panel:Hide()
        Nav._panels[key] = panel
    end
    local firstKey = Nav._order[1]
    if firstKey then
        Nav.SelectTab(firstKey)
    end
end

function Nav.SelectTab(key)
    local tab = Nav._tabs[key]
    if not tab then
        return
    end
    if Nav._activeKey and Nav._panels[Nav._activeKey] then
        Nav._panels[Nav._activeKey]:Hide()
    end
    if Nav._activeKey and Nav._buttons[Nav._activeKey] then
        Nav._buttons[Nav._activeKey]:SetLabel(Nav._tabs[Nav._activeKey].label)
    end
    Nav._activeKey = key
    local panel = Nav._panels[key]
    if panel then
        if not tab.built and type(tab.build) == "function" then
            AFN.SafeCall(tab.build, panel)
            tab.built = true
        end
        panel:Show()
    end
    if Nav._buttons[key] then
        Nav._buttons[key]:SetLabel(AFN.Theme.HEX.GOLD .. "> " .. tab.label .. AFN.Theme.HEX.RESET)
    end
    Nav.RefreshActive()
end

function Nav.RefreshActive()
    if not Nav._activeKey then
        return
    end
    local tab = Nav._tabs[Nav._activeKey]
    if tab and tab.built and type(tab.refresh) == "function" then
        AFN.SafeCall(tab.refresh, Nav._panels[Nav._activeKey])
    end
    if AFN.WindowManager and AFN.WindowManager.UpdateHeader then
        AFN.WindowManager.UpdateHeader()
    end
end

function Nav.GetActiveKey()
    return Nav._activeKey
end

function Nav.ListTabs()
    return Nav._order
end
