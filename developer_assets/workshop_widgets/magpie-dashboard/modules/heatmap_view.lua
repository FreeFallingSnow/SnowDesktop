local controls = module.require("modules/ui.lua")
local heatmap = module.require("modules/heatmap.lua")
local readings = module.require("modules/readouts.lua")
local M = {}

local fallbackWeekdays = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" }
local fallbackMonths = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" }

local function splitList(value, fallback)
    local list = {}
    if type(value) == "string" then
        for part in value:gmatch("([^|]+)") do
            part = part:match("^%s*(.-)%s*$")
            if #part > 0 then list[#list + 1] = part end
        end
    end
    return #list > 0 and list or fallback
end

local function metricValue(metric, value)
    if metric == "cost" then return readings.money(value, 0) end
    return readings.compact(value)
end

function M.build(model, copy, colors, width, key)
    local grid = model.heatmapGrid
    if not grid or not colors.heat then return nil end
    local weeks, gap = grid.weeks, 2
    local weekdayWidth = width < 220 and 17 or (width < 320 and 20 or 24)
    local gridWidth = width - weekdayWidth - 4
    local cell = (gridWidth - (weeks - 1) * gap) / weeks
    local gridHeight = 7 * cell + 6 * gap
    local radius = math.max(1, math.min(3, math.floor(cell * 0.28)))

    local less, more = copy.heatmap_less or "Less", copy.heatmap_more or "More"
    local lessWidth = math.ceil(controls.textWidth(less, 10, false))
    local moreWidth = math.ceil(controls.textWidth(more, 10, false))
    local legendItems = {
        controls.text(key .. ".less", less, 10, colors.muted,
            { width = lessWidth, height = 14 }),
    }
    for index = 0, 4 do
        legendItems[#legendItems + 1] = view.box({ key = key .. ".legend." .. index,
            width = 9, height = 9, style = { background = colors.heat[index], cornerRadius = 2 } })
    end
    legendItems[#legendItems + 1] = controls.text(key .. ".more", more, 10, colors.muted,
        { width = moreWidth, height = 14 })
    local legendWidth = lessWidth + moreWidth + 5 * 9 + 6 * gap
    local legend = view.row({ key = key .. ".legend", width = legendWidth, height = 14,
        gap = gap, alignItems = "center", children = legendItems })
    local titleText = copy.heatmap_title or "Usage heatmap"
    local title = controls.text(key .. ".title", titleText, 13, colors.text,
        { bold = true, height = 18 })
    local header
    if controls.textWidth(titleText, 13, true) + 6 + legendWidth > width then
        header = view.column({ key = key .. ".header", width = "fill", gap = 2,
            alignItems = "stretch", children = {
                title,
                view.row({ key = key .. ".legendRow", width = "fill", height = 14,
                    justifyContent = "end", children = { legend } }),
            } })
    else
        header = controls.row(key .. ".header", { title, legend }, 6)
    end

    local days = model.slots.days
    if not days.data or #days.data.series == 0 then
        local message = not days.phase and copy[days.error] or nil
        if not message then
            message = days.data and copy.noUsage or l10n.tr("lua_widget.magpie_dashboard.heatmap_loading")
        end
        local status = controls.text(key .. ".status", message, 12, colors.muted,
            { height = gridHeight + 18, textAlign = "center", verticalAlign = "center",
                textWrap = "wrap", maxLines = 3, tooltip = message })
        return controls.column(key, { header, status }, 4)
    end

    local levels = heatmap.levels(grid)
    local weekdays = splitList(l10n.tr("lua_widget.magpie_dashboard.heatmap_weekdays"),
        fallbackWeekdays)
    local months = splitList(l10n.tr("lua_widget.magpie_dashboard.heatmap_months"),
        fallbackMonths)
    local marks, previousMonth = {}, nil
    for col = 1, weeks do
        local at = time.add(grid.startAt, { days = (col - 1) * 7 + 3 })
        local month = time.parts(at).month
        if month ~= previousMonth then
            marks[#marks + 1] = { col = col, label = months[month] or tostring(month) }
            previousMonth = month
        end
    end
    local pitch = cell + gap
    local monthItems, cursor = {}, 1
    for index, mark in ipairs(marks) do
        if mark.col > cursor then
            monthItems[#monthItems + 1] = view.box({ key = key .. ".month.space." .. index,
                width = (mark.col - cursor) * pitch, height = 14 })
        end
        local nextCol = marks[index + 1] and marks[index + 1].col or weeks + 1
        local block = nextCol - mark.col
        monthItems[#monthItems + 1] = controls.text(key .. ".month." .. mark.col,
            mark.label, width < 300 and 9 or 10, colors.muted,
            { width = block * pitch - gap, height = 14 })
        if index < #marks then
            monthItems[#monthItems + 1] = view.box({ key = key .. ".month.gap." .. index,
                width = gap, height = 14 })
        end
        cursor = nextCol
    end
    local monthRow = view.row({ key = key .. ".monthMarks", width = gridWidth, height = 14,
        gap = 0, children = monthItems })
    local monthsRow = view.row({ key = key .. ".months", width = "fill", height = 14, gap = 0,
        children = { view.box({ key = key .. ".month.inset", width = weekdayWidth + 4, height = 14 }),
            monthRow } })

    local weekdayItems = {}
    for row = 1, 7 do
        local label = (row == 1 or row == 3 or row == 5 or row == 7) and weekdays[row] or ""
        weekdayItems[row] = controls.text(key .. ".weekday." .. row, label,
            width < 220 and 8 or 9, colors.muted,
            { width = weekdayWidth, height = cell, textAlign = "start" })
    end
    local weekdayColumn = view.column({ key = key .. ".weekdays", width = weekdayWidth,
        gap = gap, children = weekdayItems })

    local columns = {}
    for col = 1, weeks do
        local cells = {}
        for row = 1, 7 do
            local date = time.format(grid.ats[col][row],
                { dateStyle = "short", timeStyle = "none" })
            local value = grid.values[col][row] or 0
            local amount = metricValue(model.metric, value)
            local tooltip = date .. "\n" .. copy[model.metric] .. " · " .. amount
            cells[row] = view.box({ key = key .. ".d." .. col .. "." .. row,
                width = cell, height = cell,
                style = { background = colors.heat[levels[col][row]], cornerRadius = radius },
                tooltip = tooltip, accessibility = { label = date .. " · " .. copy[model.metric]
                    .. " " .. amount } })
        end
        columns[col] = view.column({ key = key .. ".week." .. col, width = cell,
            gap = gap, children = cells })
    end
    local gridRow = view.row({ key = key .. ".grid", width = gridWidth, height = gridHeight,
        gap = gap, children = columns })
    local body = view.row({ key = key .. ".body", width = "fill", height = gridHeight,
        gap = 4, alignItems = "start", children = { weekdayColumn, gridRow } })

    return view.column({ key = key, width = "fill", gap = 4, alignItems = "stretch",
        children = { header, monthsRow, body } })
end

return M
