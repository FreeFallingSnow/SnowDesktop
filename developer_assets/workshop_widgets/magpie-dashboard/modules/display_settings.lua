local readings = module.require("modules/readouts.lua")
local hasMulti = widget.hasFeature("settings.multiSelect")
local hasGroups = widget.hasFeature("settings.groups")
local hasShowWhen = widget.hasFeature("settings.showWhen")
local M = {}

local choiceGroups = {
    quota = { key = "quotaReadouts", agent = "Readings shown per account in the collapsed quota list. Remaining quota shows cycle percentages. Account balance shows reported money or credits, including zero. The comparison shows actual remaining quota minus the even-pace reference, when available. Full account data and charts are available in the popups." },
    usage = { key = "usageReadouts", agent = "Readings shown in the collapsed usage view. The scope is today's usage across Magpie and local sessions. This setting is independent of the detailed usage filters." },
    routing = { key = "routingReadouts", agent = "Readings shown in the collapsed routing view. Latest route and today’s gateway totals can be shown independently. Detailed route records remain available in the popup." },
    bar = { key = "barReadouts", agent = "Readings rotated on this instance's Dock or status bar while rotation is enabled. The fixed reading has its own setting. The first selection is also used for existing automatic fixed configurations." },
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
    local fixed = storage.get("barFixedReadout")
    if model.barSeconds == 0 and readings.sources[fixed] then model.barReadouts = { fixed } end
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
    local contentLabel = l10n.tr("lua_widget.magpie_dashboard.setting_content")
    local overviewGroup = hasGroups and "overview" or nil
    local barGroup = hasGroups and "bar" or nil
    local rotating = hasShowWhen and { key = "barCycle", operator = "notEquals", value = "off" } or nil
    local fields = {
        {
            key = "overviewMode", type = "select", default = "quota", options = readings.modes,
            group = overviewGroup,
            optionLabels = { labels.quota, labels.usage, labels.routing },
            label = l10n.tr("lua_widget.magpie_dashboard.overview_mode"),
            agentDescription = "Collapsed desktop view. Changing this value switches between current quotas, today's usage, and gateway routing. The full detail popup has independent navigation.",
        },
    }
    local function addReadouts(group)
        local descriptor = choiceGroups[group]
        local caption = hasShowWhen and contentLabel or captions[group]
        local options, defaults = groupOptions(group)
        local optionLabels = {}
        for index, id in ipairs(options) do optionLabels[index] = labels[id] end
        local section = group == "bar" and barGroup or overviewGroup
        local visibility
        if group == "bar" then visibility = rotating
        elseif hasShowWhen then visibility = { key = "overviewMode", operator = "equals", value = group } end
        if hasMulti then
            fields[#fields + 1] = { key = descriptor.key, type = "multiSelect", label = caption,
                group = section, showWhen = visibility,
                options = options, optionLabels = optionLabels, default = defaults,
                agentDescription = descriptor.agent }
        else
            local checked = map(defaults)
            for index, id in ipairs(options) do
                fields[#fields + 1] = { key = descriptor.key .. "_" .. id, type = "bool",
                    group = section, showWhen = visibility,
                    label = optionLabels[index], default = checked[id] == true,
                    agentDescription = descriptor.agent .. " Toggles the reading named by this option." }
            end
        end
    end
    for _, group in ipairs(readings.modes) do addReadouts(group) end
    if hasBar then
        local intervals = { "off", "5", "10", "20", "30" }
        local names = { l10n.tr("lua_widget.magpie_dashboard.bar_fixed") }
        for index = 2, #intervals do
            names[index] = l10n.tr("lua_widget.magpie_dashboard.bar_interval", intervals[index])
        end
        fields[#fields + 1] = {
            key = "barCycle", type = "select", default = "off", options = intervals, optionLabels = names,
            group = barGroup,
            label = l10n.tr("lua_widget.magpie_dashboard.bar_cycle"),
            agentDescription = "Time between readings on this instance's Dock or status bar. Fixed mode uses the fixed display setting. Timed mode uses the rotation selections and pauses while the instance is hidden.",
        }
        local options = { "auto" }
        local optionLabels = { l10n.tr("lua_widget.magpie_dashboard.bar_default_readout") }
        for _, id in ipairs(barOptions) do
            options[#options + 1], optionLabels[#optionLabels + 1] = id, labels[id]
        end
        fields[#fields + 1] = {
            key = "barFixedReadout", type = "select", default = "auto", options = options, optionLabels = optionLabels,
            label = l10n.tr("lua_widget.magpie_dashboard.bar_fixed_readout"), group = barGroup,
            showWhen = hasShowWhen and { key = "barCycle", operator = "equals", value = "off" } or nil,
            agentDescription = "The reading shown while rotation is off. Automatic retains the first previously selected bar reading, which defaults to remaining quota. Choose an explicit reading to change the fixed display immediately.",
        }
        addReadouts("bar")
        fields[#fields + 1] = {
            key = "barRotateAccounts", type = "bool", default = true,
            group = barGroup, showWhen = rotating,
            label = l10n.tr("lua_widget.magpie_dashboard.bar_cycle_accounts"),
            agentDescription = "When timed bar rotation is enabled, show selected quota readings for each eligible account in the configured account order. Turn off to use the first eligible account for each quota reading.",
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
