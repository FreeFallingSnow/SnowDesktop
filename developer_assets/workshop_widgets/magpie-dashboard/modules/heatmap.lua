local M = { cell = 5, gap = 2, maxWeeks = 53, defaultWeeks = 13 }

local colors = {
    [0] = string.char(128, 128, 128, 36),
    string.char(52, 72, 128, 190),
    string.char(69, 96, 178, 220),
    string.char(88, 121, 224, 240),
    string.char(114, 148, 255, 255),
    string.char(160, 186, 255, 255),
}
local clear = string.char(0, 0, 0, 0)

local function dayNumber(year, month, day)
    if month <= 2 then year = year - 1 end
    local era = math.floor(year / 400)
    local yoe = year - era * 400
    local mp = month + (month > 2 and -3 or 9)
    return era * 146097 + yoe * 365 + math.floor(yoe / 4) - math.floor(yoe / 100)
        + math.floor((153 * mp + 2) / 5) + day - 1
end

local function isoDate(parts)
    return string.format("%04d-%02d-%02d", parts.year, parts.month, parts.day)
end

local function calendarPosition(now, firstAt)
    local parts = time.parts(now)
    local today = dayNumber(parts.year, parts.month, parts.day)
    local info = calendar.dateInfo(isoDate(parts))
    local weekday = info.weekday - 1
    local todayWeekStart = today - weekday
    if not firstAt then
        return M.defaultWeeks, todayWeekStart - (M.defaultWeeks - 1) * 7
    end
    local first = time.parts(firstAt)
    local firstDay = dayNumber(first.year, first.month, first.day)
    local firstInfo = calendar.dateInfo(isoDate(first))
    local firstWeekStart = firstDay - (firstInfo.weekday - 1)
    local weeks = math.floor((todayWeekStart - firstWeekStart) / 7) + 1
    if weeks < 1 then weeks = 1 end
    if weeks > M.maxWeeks then
        return M.maxWeeks, todayWeekStart - (M.maxWeeks - 1) * 7
    end
    return weeks, firstWeekStart
end

function M.build(days, metric, now, since)
    local weeks, start = calendarPosition(now, since)
    local width = weeks * M.cell + (weeks - 1) * M.gap
    local height = 7 * M.cell + 6 * M.gap
    local values, covered, maximum = {}, {}, 0
    for col = 1, weeks do
        values[col], covered[col] = {}, {}
    end
    for _, day in ipairs(days or {}) do
        if day.at then
            local at = time.parts(day.at)
            local index = dayNumber(at.year, at.month, at.day) - start
            if index >= 0 and index < weeks * 7 then
                local col, row = math.floor(index / 7) + 1, index % 7 + 1
                covered[col][row] = true
                local value = tonumber(day[metric]) or 0
                if value > (values[col][row] or 0) then values[col][row] = value end
                maximum = math.max(maximum, value)
            end
        end
    end
    return { weeks = weeks, width = width, height = height,
        values = values, covered = covered, maximum = maximum }
end

function M.rgba(grid)
    local levels = {}
    for col = 1, grid.weeks do
        levels[col] = {}
        for row = 1, 7 do
            local value = grid.covered[col][row] and (grid.values[col][row] or 0) or nil
            local level = nil
            if value ~= nil then
                level = 0
                if value > 0 and grid.maximum > 0 then
                    level = math.max(1, math.min(5,
                        math.ceil(math.sqrt(value / grid.maximum) * 5)))
                end
            end
            levels[col][row] = level
        end
    end
    local pixels = {}
    for y = 0, grid.height - 1 do
        local row = math.floor(y / (M.cell + M.gap)) + 1
        local insideRow = y % (M.cell + M.gap) < M.cell
        for x = 0, grid.width - 1 do
            local col = math.floor(x / (M.cell + M.gap)) + 1
            local color = clear
            if insideRow and x % (M.cell + M.gap) < M.cell and row <= 7 and col <= grid.weeks then
                local level = levels[col][row]
                if level ~= nil then color = colors[level] end
            end
            pixels[y * grid.width + x + 1] = color
        end
    end
    return table.concat(pixels)
end

return M
