-- Magpie v0.1.5692 tray reference: quotaCycle, quotaEta and quotaSpark.
-- https://github.com/yetone/magpie/blob/v0.1.5692/internal/gui/assets/app.js#L16801
local M = {}
local day, slack = 86400000, 300000
local width, height = 240, 40
M.width, M.height = width, height

local function cycleBreak(earlier, later)
    if not earlier.reset and not later.reset then return later.value > earlier.value + 5 end
    if not earlier.reset or not later.reset or earlier.reset <= later.at then return true end
    local shift, elapsed = later.reset - earlier.reset, later.at - earlier.at
    local rolling = shift > 0 and math.abs(shift - elapsed) <= slack
    if not rolling and math.abs(shift) <= slack and later.value > earlier.value + 5 then return true end
    return shift > elapsed + slack or shift < -slack
end

local function depletion(points, start, reset, now, last)
    if last.value <= 0 then return nil, false end
    local first = #points
    while first > 1 and points[first - 1].value >= points[first].value
        and now - points[first - 1].at <= 7 * day do
        first = first - 1
    end
    local spansDays = reset and reset - start > day
    local time0, left0, slope
    if #points - first >= 2 and last.at - points[first].at >= (spansDays and day or 3600000) then
        time0 = points[first].at
        local n = #points - first + 1
        local sx, sy, sxx, sxy = 0, 0, 0, 0
        for index = first, #points do
            local point = points[index]
            local x = (point.at - time0) / day
            sx, sy = sx + x, sy + point.value
            sxx, sxy = sxx + x * x, sxy + x * point.value
        end
        local divisor = n * sxx - sx * sx
        if divisor <= 0 then return nil, false end
        slope = (n * sxy - sx * sy) / divisor
        left0 = (sy - slope * sx) / n
    elseif spansDays and first == 1 and last.start and last.at - start >= day then
        time0, left0 = start, 100
        slope = (last.value - 100) / ((last.at - start) / day)
    else
        return nil, false
    end
    if slope >= 0 then return nil, reset ~= nil end
    local emptyAt = math.floor(time0 - left0 / slope * day)
    if emptyAt <= now then return nil, false end
    if emptyAt - now > 365 * day then return nil, reset ~= nil end
    return emptyAt, reset ~= nil and emptyAt >= reset
end

-- Use the same cycle baseline for the glance reading and the history chart.
function M.evenUsage(window, now, resetHint, startHint)
    local reset = window.reset or resetHint
    if not reset or reset <= now then return nil end
    local start
    if window.start and window.start < reset then
        start = window.start
    elseif resetHint and startHint and math.abs(reset - resetHint) <= slack then
        start = startHint + reset - resetHint
    else
        local amount, unit = window.label:lower():match("^(%d+)%s+(%a+)$")
        local divisor = ({ hour = 24, hours = 24, day = 1, days = 1 })[unit]
        if amount and divisor then start = reset - tonumber(amount) * day / divisor end
    end
    if not start or start >= reset or start > now then return nil end
    return 100 * (now - start) / (reset - start)
end

function M.prepare(window, records, now, readPoint)
    local newest, lastIndex
    for index = #records, 1, -1 do
        local point = readPoint(records[index])
        if point and point.at <= now then
            newest, lastIndex = point, index
            break
        end
    end
    if not newest then return nil end
    local reset, start = window.reset or newest.reset, window.start or newest.start
    if start and not window.start and reset and newest.reset then start = start + (reset - newest.reset) end

    -- Walk back to the last reset. The raster cannot resolve thousands of
    -- separate samples, so dense histories retain the most recent readings.
    local reverse, nextPoint, preceding = { newest }, newest, nil
    for index = lastIndex - 1, math.max(1, lastIndex - 639), -1 do
        local point = readPoint(records[index])
        if point then
            if cycleBreak(point, nextPoint) then
                preceding = point
                break
            end
            reverse[#reverse + 1], nextPoint = point, point
        end
    end
    local first = reverse[#reverse]
    local cycleStart = first.start or first.at
    if preceding then
        if not preceding.reset or preceding.reset > first.at then
            if cycleStart <= preceding.at or cycleStart > first.at then cycleStart = first.at end
        else
            cycleStart = math.max(cycleStart, preceding.reset)
        end
    end
    if start and reset and newest.reset and math.abs(reset - newest.reset) <= slack then
        start = math.max(start, cycleStart)
    end
    start = math.min(start or cycleStart, now)
    if reset and reset <= now then reset = nil end
    local finish = reset or now
    if finish <= start then return nil end

    local points = {}
    for i = #reverse, 1, -1 do
        if reverse[i].at >= start then points[#points + 1] = reverse[i] end
    end
    if #points == 0 then return nil end
    local emptyAt, lasts = depletion(points, start, reset, now, newest)
    return {
        start = start, finish = finish, reset = reset, points = points, last = newest.value,
        emptyAt = emptyAt, lasts = lasts,
        evenUsed = reset and 100 * math.max(0, math.min(1, (now - start) / (reset - start))),
    }
end

local blankPixels

-- Draw the reference over the full cycle, and shade only the interval
-- covered by readings. The transparent tail carries the reference alone.
function M.rgba(curve)
    if not blankPixels then
        blankPixels = {}
        local clear = string.char(0, 0, 0, 0)
        for i = 1, width * height do blankPixels[i] = clear end
    end
    local pixels = table.move(blankPixels, 1, width * height, 1, {})
    local solid = string.char(51, 109, 252, 255)
    local dashed = string.char(112, 151, 255, 190)
    local ahead = string.char(43, 173, 121, 63)
    local behind = string.char(231, 158, 64, 79)
    local function put(x, y, color)
        if y >= 0 and y < height then pixels[y * width + x + 1] = color end
    end
    local function xy(point)
        return math.max(0, math.min(width - 1,
            (point.at - curve.start) / (curve.finish - curve.start) * (width - 1))),
            (1 - point.value / 100) * (height - 1)
    end

    -- Reduce dense inputs to a column envelope before coloring pixels.
    local columns = {}
    local x1, y1 = xy(curve.points[1])
    columns[math.floor(x1 + 0.5)] = y1
    for i = 2, #curve.points do
        local x2, y2 = xy(curve.points[i])
        if x2 > x1 then
            for x = math.ceil(x1), math.floor(x2) do
                columns[x] = y1 + (y2 - y1) * (x - x1) / (x2 - x1)
            end
        end
        columns[math.floor(x2 + 0.5)] = y2
        x1, y1 = x2, y2
    end

    local previousY
    for x = 0, width - 1 do
        local y = columns[x]
        local ref = math.floor(x * (height - 1) / (width - 1) + 0.5)
        if y then
            y = math.floor(y + 0.5)
            if curve.reset then
                local color = y < ref and ahead or behind
                for row = math.min(y, ref), math.max(y, ref) do put(x, row, color) end
            end
        end
        if curve.reset and x % 9 < 5 then put(x, ref, dashed) end
        if y then
            local from = previousY or y
            for row = math.min(y, from), math.max(y, from) do put(x, row, solid) end
            put(x, y + (y == height - 1 and -1 or 1), solid)
        end
        previousY = y
    end
    return table.concat(pixels)
end

return M
