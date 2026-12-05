local readings = module.require("modules/readouts.lua")
local hasGroups = widget.hasFeature("settings.groups")
local hasCountCondition = widget.hasFeature("settings.multiSelect.countCondition")
local M = {}
local intervals = { "5", "10", "20", "30" }

function M.read(model)
    local mode = storage.get("overviewMode")
    model.overviewMode = readings.groups[mode] and mode or "quota"
    model.barSeconds = 5
    local seconds = tostring(storage.get("barCycle"))
    for _, interval in ipairs(intervals) do
        if seconds == interval then model.barSeconds = tonumber(interval) end
    end
    model.barAccounts = nil
    for _, key in ipairs(storage.keys()) do
        if key == "barAccounts" then
            local stored = storage.get(key)
            if type(stored) == "table" then
                local selected = {}
                for id, value in pairs(stored) do
                    if type(id) == "string" and value == true then selected[id] = true
                    elseif type(id) == "number" and type(value) == "string" then selected[value] = true end
                end
                model.barAccounts = selected
                if model.nativeBarSettings and next(stored) and stored[1] == nil then
                    local ids = {}
                    for id in pairs(selected) do ids[#ids + 1] = id end
                    table.sort(ids)
                    storage.set(key, ids)
                end
            end
            break
        end
    end
    local hideName = storage.get("barHideName")
    if model.nativeBarSettings and type(hideName) == "boolean" then
        storage.set("barHideName", hideName and "1" or "0")
    end
    model.barHideName = hideName == true or hideName == "1" or hideName == "true"
    local order = storage.get("accountOrder")
    model.accountOrder = type(order) == "table" and order or {}
end

function M.fields(hasBar, nativeBarSettings)
    local fields = {}
    if hasBar then
        local group = hasGroups and "bar" or nil
        if nativeBarSettings then
            fields[#fields + 1] = {
                key = "barAccounts", type = "multiSelect", dynamicOptions = true, default = {},
                group = group, label = l10n.tr("lua_widget.magpie_dashboard.bar_accounts"),
                description = l10n.tr("lua_widget.magpie_dashboard.bar_items_help"),
                agentDescription = "Magpie quota windows and balances available in this instance's Dock or status bar. Each account can have separate hourly, weekly, monthly or other windows and a balance. One selected item stays fixed; several rotate in the order shown. Clear all choices to leave the bar empty, or reset to use the first available account's primary reading.",
            }
            fields[#fields + 1] = {
                key = "barHideName", type = "bool", default = false,
                group = group, label = l10n.tr("lua_widget.magpie_dashboard.bar_hide_name"),
                description = l10n.tr("lua_widget.magpie_dashboard.bar_hide_name_help"),
                enabledWhen = hasCountCondition and { key = "barAccounts", operator = "countEquals", value = { 1, "/" } } or nil,
                agentDescription = "Hide the visible provider name when exactly one account is selected. With no account or several accounts this setting is unavailable and its saved value is retained. Provider names remain in hover tooltips and in multi-account rotation.",
            }
        end
        local names = {}
        for index, interval in ipairs(intervals) do
            names[index] = l10n.tr("lua_widget.magpie_dashboard.bar_interval", interval)
        end
        fields[#fields + 1] = {
            key = "barCycle", type = "select", default = intervals[1], options = intervals, optionLabels = names,
            group = group,
            label = l10n.tr("lua_widget.magpie_dashboard.bar_cycle"),
            description = not nativeBarSettings and l10n.tr("lua_widget.magpie_dashboard.bar_accounts_help") or nil,
            agentDescription = "Time between selected quota windows or balances in the Dock or status bar while visible. One selection stays fixed; multiple selections rotate in the order shown.",
        }
    end
    local groups
    if hasGroups then
        groups = {}
        if hasBar then
            groups[#groups + 1] = { id = "bar", label = l10n.tr("lua_widget.magpie_dashboard.settings_bars"),
                collapsible = true, defaultExpanded = true }
        end
        groups[#groups + 1] = { id = "advanced", label = l10n.tr("lua_widget.magpie_dashboard.settings_advanced"),
            collapsible = true, defaultExpanded = false }
    end
    return fields, groups
end

return M
