local enabled = module.require("modules/visual.lua").enabled
local canGroupFields = widget.hasFeature("settings.groups")
local canHideFields = widget.hasFeature("settings.showWhen")
local canDisableFields = widget.hasFeature("settings.dependencies")
local hasSubmenus = widget.hasFeature("interaction.contextMenu.submenu")
local keepOpen = widget.hasFeature("interaction.contextMenu.keepOpen")

local M = {}
local alignments = {"left", "center", "right"}
local alignmentLabels = {left = "align_start", center = "align_center", right = "align_end"}
local scales = {75, 100, 125, 150}
local minScale, maxScale = 50, 200
local icons = {
    left = utf8.char(0xF79F), -- text_align_left_20_regular
    center = utf8.char(0xF799), -- text_align_center_20_regular
    right = utf8.char(0xF7A1), -- text_align_right_20_regular
    dots = utf8.char(0xE824), -- more_horizontal_20_regular
    size = utf8.char(0xF66C), -- resize_20_regular
    fixed = utf8.char(0xF67C), -- ruler_20_regular
    adaptive = utf8.char(0xE07C), -- arrow_autofit_width_20_regular
    settings = utf8.char(0xF6A9), -- settings_20_regular
}
local verticalAlignmentIcons = {
    left = utf8.char(0xF817), -- textbox_align_top_20_regular
    center = utf8.char(0xF815), -- textbox_align_middle_20_regular
    right = utf8.char(0xF813), -- textbox_align_bottom_20_regular
}

function M.alignment()
    local value = storage.get("dockAlignment")
    return (value == "left" or value == "right") and value or "center"
end

local function sizeMode()
    return storage.get("dockSizeMode") == "adaptive" and "adaptive" or "fixed"
end

function M.isAdaptive()
    return sizeMode() == "adaptive"
end

local function canToggleDots()
    return M.alignment() == "center" and not M.isAdaptive()
end

function M.showDots()
    return canToggleDots() and enabled("dockDots", true)
end

local function widthScale()
    local percent = tonumber(storage.get("dockWidthScale")) or 100
    return math.min(maxScale, math.max(minScale, percent))
end

function M.repairSavedValues()
    -- The settings page reads these legacy fields as strings. Earlier Dock
    -- menu actions wrote typed values, which blocked the settings snapshot.
    local dots = storage.get("dockDots")
    if type(dots) == "boolean" then
        storage.set("dockDots", dots and "1" or "0")
    end
    if type(storage.get("dockWidthScale")) == "number" then
        storage.set("dockWidthScale", tostring(math.floor(widthScale())))
    end
end

function M.fixedExtent(default, minimum, maximum)
    local legacy = tonumber(storage.get("dockFixedExtent")) or 0
    local base = legacy > 0 and math.min(maximum, math.max(minimum, legacy)) or default
    return math.min(maximum, math.max(minimum, base * widthScale() / 100))
end

function M.addSettings(settings, labels)
    if canGroupFields then
        settings.groups[#settings.groups + 1] = {id = "dock", label = labels.group_dock}
    end
    local fields = settings.fields
    local group = canGroupFields and "dock" or nil
    fields[#fields + 1] = {
        key = "dockAlignment", type = "select", label = labels.dock_alignment, default = "center", group = group,
        options = alignments, optionLabels = {labels.align_start, labels.align_center, labels.align_end},
        agentDescription = "Aligns each lyric line or column along the Dock. Start places it at the left on a horizontal Dock and at the top on a vertical Dock. End places it at the right or bottom. Center aligns it in the middle. The end dots require Center alignment and Fixed sizing.",
    }
    fields[#fields + 1] = {
        key = "dockDots", type = "bool", label = labels.dock_dots, default = true, group = group,
        enabledWhen = canDisableFields and {key = "dockAlignment", operator = "equals", value = "center"} or nil,
        showWhen = canHideFields and {key = "dockSizeMode", operator = "equals", value = "fixed"} or nil,
        agentDescription = "Shows three faint dots at each end of centered, fixed-size Dock lyrics when space permits. Adaptive hides this setting and its Dock menu entry. Start and End disable the setting. The saved preference is restored when Fixed and Center are selected again.",
    }
    fields[#fields + 1] = {
        key = "dockSizeMode", type = "select", label = labels.dock_sizing, default = "fixed", group = group,
        options = {"fixed", "adaptive"}, optionLabels = {labels.dock_fixed, labels.dock_adaptive},
        agentDescription = "Controls the Dock slot width on a horizontal bar and its height on a vertical bar. Fixed applies the saved width scale and stays steady as lyrics change. Adaptive fits the current line with minimal insets and room for at least three full-width characters, then wraps at the size limit. Adaptive hides the end dots.",
    }
    fields[#fields + 1] = {
        key = "dockWidthScale", type = "int", label = labels.dock_width_scale, default = 100, group = group,
        min = minScale, max = maxScale, step = 5,
        showWhen = canHideFields and {key = "dockSizeMode", operator = "equals", value = "fixed"} or nil,
        agentDescription = "Scales Fixed Dock width (horizontal) or height (vertical) from 50% to 200%. At 100% the slot uses its base size derived from Dock thickness, or a previously saved explicit fixed pixel size. The result is bounded to 48–480 logical pixels. Adaptive sizing ignores this setting.",
    }
end

local function entry(id, label, icon, selected, current)
    return {id = id, label = label .. (selected and current or ""), icon = icon, iconFont = "fluent"}
end

function M.menu(labels, current, vertical)
    local align = M.alignment()
    local mode = sizeMode()
    local alignItems = {}
    local alignIcons = vertical and verticalAlignmentIcons or icons
    for _, value in ipairs(alignments) do
        local item = entry("dock.align." .. value, labels[alignmentLabels[value]], alignIcons[value], align == value, current)
        item.keepOpen = keepOpen
        alignItems[#alignItems + 1] = item
    end
    local dots
    if mode == "fixed" then
        dots = entry("dock.dots", labels.dock_dots, icons.dots, M.showDots(), current)
        dots.enabled = canToggleDots()
    end
    local sizing = {
        entry("dock.size.fixed", labels.dock_fixed, icons.fixed, mode == "fixed", current),
        entry("dock.size.adaptive", labels.dock_adaptive, icons.adaptive, mode == "adaptive", current),
    }
    if not hasSubmenus then
        alignItems[#alignItems + 1] = {type = "separator"}
        if dots then alignItems[#alignItems + 1] = dots end
        alignItems[#alignItems + 1] = sizing[1]
        alignItems[#alignItems + 1] = sizing[2]
        return alignItems
    end

    sizing[#sizing + 1] = {type = "separator"}
    local percent = widthScale()
    for _, value in ipairs(scales) do
        sizing[#sizing + 1] = entry("dock.scale." .. value, value .. "%", icons.fixed,
            mode == "fixed" and percent == value, current)
    end
    sizing[#sizing + 1] = entry("dock.customScale", labels.dock_custom_scale, icons.settings)
    local items = {
        {label = labels.dock_alignment, icon = alignIcons.center, iconFont = "fluent", children = alignItems},
    }
    if dots then items[#items + 1] = dots end
    items[#items + 1] = {label = labels.dock_sizing, icon = icons.size, iconFont = "fluent", children = sizing}
    return items
end

function M.handleAction(event)
    if event.surface ~= "dock" or event.source ~= "contextMenu" then return false end
    local id = event.id
    if id == "dock.dots" then
        if canToggleDots() then storage.set("dockDots", M.showDots() and "0" or "1") end
    elseif id == "dock.size.fixed" or id == "dock.size.adaptive" then
        storage.set("dockSizeMode", id == "dock.size.fixed" and "fixed" or "adaptive")
    elseif id == "dock.customScale" then
        storage.set("dockSizeMode", "fixed")
        widget.openSettings()
    else
        for _, value in ipairs(alignments) do
            if id == "dock.align." .. value then
                storage.set("dockAlignment", value)
                return true
            end
        end
        for _, value in ipairs(scales) do
            if id == "dock.scale." .. value then
                storage.set("dockWidthScale", tostring(value))
                storage.set("dockSizeMode", "fixed")
                return true
            end
        end
        return false
    end
    return true
end

return M
