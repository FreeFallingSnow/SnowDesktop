local M = { weeks = 26, cell = 5, gap = 2 }
M.width = M.weeks * M.cell + (M.weeks - 1) * M.gap
M.height = 7 * M.cell + 6 * M.gap

local colors = {
    [0] = string.char(128, 128, 128, 36),
    string.char(61, 79, 139, 170),
    string.char(73, 97, 185, 205),
    string.char(90, 121, 229, 235),
    string.char(114, 146, 255, 250),
    string.char(145, 171, 255, 255),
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

function M.build(days, metric, now)
    local parts = time.parts(now)
    local today = dayNumber(parts.year, parts.month, parts.day)
    local info = calendar.dateInfo(string.format("%04d-%02d-%02d", parts.year, parts.month, parts.day))
    local weekday = (info.weekday + 5) % 7
    local start = today - (M.weeks - 1) * 7 - weekday
    local values, maximum = {}, 0
    for col = 1, M.weeks do values[col] = {} end
    for _, day in ipairs(days or {}) do
        local value = tonumber(day[metric]) or 0
        if value > 0 then
            local at = time.parts(day.at)
            local index = dayNumber(at.year, at.month, at.day) - start
            if index >= 0 and index <= (M.weeks - 1) * 7 + weekday then
                local col, row = math.floor(index / 7) + 1, index % 7 + 1
                if value > (values[col][row] or 0) then values[col][row] = value end
                maximum = math.max(maximum, value)
            end
        end
    end
    return { values = values, maximum = maximum }
end

function M.visibleStart(now)
    local parts = time.parts(now)
    local info = calendar.dateInfo(string.format("%04d-%02d-%02d", parts.year, parts.month, parts.day))
    local weekday = (info.weekday + 5) % 7
    return time.add(now, { days = -((M.weeks - 1) * 7 + weekday) })
end

function M.rgba(grid)
    local levels = {}
    for col = 1, M.weeks do
        levels[col] = {}
        for row = 1, 7 do
            local value = grid.values[col][row] or 0
            local level = 0
            if value > 0 and grid.maximum > 0 then
                level = math.max(1, math.min(5, math.ceil(math.sqrt(value / grid.maximum) * 5)))
            end
            levels[col][row] = level
        end
    end
    local pixels = {}
    for y = 0, M.height - 1 do
        local row = math.floor(y / (M.cell + M.gap)) + 1
        local insideRow = y % (M.cell + M.gap) < M.cell
        for x = 0, M.width - 1 do
            local col = math.floor(x / (M.cell + M.gap)) + 1
            local color = clear
            if insideRow and x % (M.cell + M.gap) < M.cell and row <= 7 and col <= M.weeks then
                color = colors[levels[col][row]]
            end
            pixels[y * M.width + x + 1] = color
        end
    end
    return table.concat(pixels)
end

return M
