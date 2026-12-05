local readings = module.require("modules/readouts.lua")
local hasGroups = widget.hasFeature("settings.groups")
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
    local selected = storage.get("barAccounts")
    model.barAccounts = type(selected) == "table" and selected or nil
    model.barHideName = storage.get("barHideName") == true
    local order = storage.get("accountOrder")
    model.accountOrder = type(order) == "table" and order or {}
end

function M.fields(hasBar)
    local labels = readings.labels()
    local fields = {
        {
            key = "overviewMode", type = "select", default = "quota", options = readings.modes,
            group = hasGroups and "overview" or nil,
            optionLabels = { labels.quota, labels.usage, labels.routing },
            label = l10n.tr("lua_widget.magpie_dashboard.overview_mode"),
            agentDescription = "Collapsed desktop view. Switches between current quotas, today's usage, and gateway routing. Each view shows every available summary metric. The full detail popup has independent navigation.",
        },
    }
    if hasBar then
        local names = {}
        for index, interval in ipairs(intervals) do
            names[index] = l10n.tr("lua_widget.magpie_dashboard.bar_interval", interval)
        end
        fields[#fields + 1] = {
            key = "barCycle", type = "select", default = intervals[1], options = intervals, optionLabels = names,
            group = hasGroups and "bar" or nil,
            label = l10n.tr("lua_widget.magpie_dashboard.bar_cycle"),
            description = l10n.tr("lua_widget.magpie_dashboard.bar_accounts_help"),
            agentDescription = "Time between selected accounts in the Dock or status bar. Open Bar accounts in the bar popup to select accounts. One account stays fixed; two or more rotate in the quota list order while visible. The bar shows remaining quota when available, otherwise the account balance. The popup also lets you hide the provider name for a single selected account.",
        }
    end
    local groups
    if hasGroups then
        groups = { { id = "overview", label = l10n.tr("lua_widget.magpie_dashboard.settings_desktop") } }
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
