local M = { weeks = 26, levels = 5 }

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

function M.build(days, metric, now)
    local parts = time.parts(now)
    local today = dayNumber(parts.year, parts.month, parts.day)
    local info = calendar.dateInfo(isoDate(parts))
    local weekday = (info.weekday + 5) % 7
    local start = today - (M.weeks - 1) * 7 - weekday
    local startAt = time.add(now, { days = -((M.weeks - 1) * 7 + weekday) })
    local values, ats = {}, {}
    for col = 1, M.weeks do
        values[col], ats[col] = {}, {}
        for row = 1, 7 do
            values[col][row] = 0
            ats[col][row] = time.add(startAt, { days = (col - 1) * 7 + row - 1 })
        end
    end
    for _, day in ipairs(days or {}) do
        if day.at then
            local at = time.parts(day.at)
            local index = dayNumber(at.year, at.month, at.day) - start
            if index >= 0 and index < M.weeks * 7 then
                local col, row = math.floor(index / 7) + 1, index % 7 + 1
                local value = tonumber(day[metric]) or 0
                if value > values[col][row] then
                    values[col][row] = value
                    ats[col][row] = day.at
                end
            end
        end
    end
    local positive = {}
    for col = 1, M.weeks do
        for row = 1, 7 do
            local value = values[col][row]
            if value > 0 then positive[#positive + 1] = value end
        end
    end
    table.sort(positive)
    return { weeks = M.weeks, startAt = startAt, values = values,
        ats = ats, positiveValues = positive }
end

function M.windowStart(now)
    local parts = time.parts(now)
    local info = calendar.dateInfo(isoDate(parts))
    local weekday = (info.weekday + 5) % 7
    return isoDate(time.parts(time.add(now, { days = -((M.weeks - 1) * 7 + weekday) })))
end

function M.levels(grid)
    local positives = grid.positiveValues or {}
    local count = #positives
    local result = {}
    for col = 1, grid.weeks do
        result[col] = {}
        for row = 1, 7 do
            local value = grid.values[col][row] or 0
            local level = 0
            if value > 0 and count > 0 then
                local low, high = 1, count
                while low < high do
                    local middle = math.floor((low + high) / 2)
                    if positives[middle] < value then low = middle + 1 else high = middle end
                end
                level = math.max(1, math.min(4, math.ceil(low * 4 / count)))
            end
            result[col][row] = level
        end
    end
    return result
end

return M
