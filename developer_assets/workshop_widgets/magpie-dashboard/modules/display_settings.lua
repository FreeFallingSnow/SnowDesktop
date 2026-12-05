local readings = module.require("modules/readouts.lua")
local hasMulti = widget.hasFeature("settings.multiSelect")
local M = {}

local choiceGroups = {
    quota = { key = "quotaReadouts", agent = "Readings shown per account in the collapsed quota list. Remaining shows the available quota windows or the balance for an account with no quota windows. Pace appears when a valid cycle reference is available. Full account data and charts are available in the popups." },
    usage = { key = "usageReadouts", agent = "Readings shown in the collapsed usage view. The scope is today's usage across Magpie and local sessions. This setting is independent of the detailed usage filters." },
    routing = { key = "routingReadouts", agent = "Readings shown in the collapsed routing view. Latest route and today’s gateway totals can be shown independently. Detailed route records remain available in the popup." },
    bar = { key = "barReadouts", agent = "Readings available to this widget instance's Dock or status bar display. Fixed mode shows the first selected reading in the listed order. Timed mode cycles through selected readings." },
}

local barOptions = {}
for _, mode in ipairs(readings.modes) do
    for _, id in ipairs(readings.groups[mode]) do barOptions[#barOptions + 1] = id end
end

local function groupOptions(group)
    if group == "bar" then return barOptions, { "remaining" } end
    return readings.groups[group], readings.defaults[group]
end

local function map(values)
    local selected = {}
    if type(values) == "table" then
        for _, value in ipairs(values) do selected[value] = true end
    end
    return selected
end

local function enabledOptions(group)
    local descriptor = choiceGroups[group]
    local options, defaults = groupOptions(group)
    local chosen = storage.get(descriptor.key)
    local checked = map(type(chosen) == "table" and chosen or defaults)
    local selected = {}
    for _, id in ipairs(options) do
        local enabled = checked[id]
        if not hasMulti then
            local saved = storage.get(descriptor.key .. "_" .. id)
            if type(saved) == "boolean" then enabled = saved end
        end
        if enabled then selected[#selected + 1] = id end
    end
    return selected
end

function M.read(model)
    local mode = storage.get("overviewMode")
    model.overviewMode = readings.groups[mode] and mode or "quota"
    model.overviewFields = {
        quota = enabledOptions("quota"), usage = enabledOptions("usage"), routing = enabledOptions("routing"),
    }
    model.barReadouts = enabledOptions("bar")
    model.barSeconds = tonumber(storage.get("barCycle")) or 0
    model.barRotateAccounts = storage.get("barRotateAccounts") ~= false
    local order = storage.get("accountOrder")
    model.accountOrder = type(order) == "table" and order or {}
end

function M.fields(hasBar)
    local labels = readings.labels()
    local captions = {
        quota = l10n.tr("lua_widget.magpie_dashboard.quota_readouts"),
        usage = l10n.tr("lua_widget.magpie_dashboard.usage_readouts"),
        routing = l10n.tr("lua_widget.magpie_dashboard.routing_readouts"),
        bar = l10n.tr("lua_widget.magpie_dashboard.bar_readouts"),
    }
    local fields = {
        {
            key = "overviewMode", type = "select", default = "quota", options = readings.modes,
            optionLabels = { labels.quota, labels.usage, labels.routing },
            label = l10n.tr("lua_widget.magpie_dashboard.overview_mode"),
            agentDescription = "Collapsed desktop view. Changing this value switches between current quotas, today's usage, and gateway routing. The full detail popup has independent navigation.",
        },
    }
    local groups = { "quota", "usage", "routing" }
    if hasBar then groups[#groups + 1] = "bar" end
    for _, group in ipairs(groups) do
        local descriptor, caption = choiceGroups[group], captions[group]
        local options, defaults = groupOptions(group)
        local optionLabels = {}
        for index, id in ipairs(options) do optionLabels[index] = labels[id] end
        if hasMulti then
            fields[#fields + 1] = { key = descriptor.key, type = "multiSelect", label = caption,
                options = options, optionLabels = optionLabels, default = defaults,
                agentDescription = descriptor.agent }
        else
            local checked = map(defaults)
            for index, id in ipairs(options) do
                fields[#fields + 1] = { key = descriptor.key .. "_" .. id, type = "bool",
                    label = caption .. " · " .. optionLabels[index], default = checked[id] == true,
                    agentDescription = descriptor.agent .. " Toggles the reading named by this option." }
            end
        end
    end
    if hasBar then
        local intervals = { "off", "5", "10", "20", "30" }
        local names = { l10n.tr("lua_widget.magpie_dashboard.bar_fixed") }
        for index = 2, #intervals do
            names[index] = l10n.tr("lua_widget.magpie_dashboard.bar_interval", intervals[index])
        end
        fields[#fields + 1] = {
            key = "barCycle", type = "select", default = "off", options = intervals, optionLabels = names,
            label = l10n.tr("lua_widget.magpie_dashboard.bar_cycle"),
            agentDescription = "Time between readings on this instance's Dock or status bar display, in seconds. Fixed mode holds the first chosen reading. Rotation pauses while the instance is hidden.",
        }
        fields[#fields + 1] = {
            key = "barRotateAccounts", type = "bool", default = true,
            label = l10n.tr("lua_widget.magpie_dashboard.bar_cycle_accounts"),
            agentDescription = "When timed bar rotation is enabled, show selected quota readings for each eligible account in the configured account order. Turn off to use the first eligible account for each quota reading.",
        }
    end
    return fields
end

return M
