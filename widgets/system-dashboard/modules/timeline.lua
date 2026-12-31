-- All placements share the same time window. A repaint or a sample from
-- another sensor must not move the right edge of this series.
local timeline = {}
local window = 60000
-- Telemetry can arrive late and catch up on the next tick. Use the same
-- expiry as the live reading. An explicit missing value always breaks a line.
local gap = module.require("modules/readings.lua").freshnessMs

function timeline.history(handle, adapterId)
    if not handle then return {} end
    return handle:history({adapterId = adapterId, anchor = "latest", includePrevious = true})
end

-- Clip the segment crossing the left edge. Never project the first known
-- sample backwards into a cold start, an unavailable channel or an outage.
local function leftValue(series, limit)
    local a, b = series.samples[series.first - 1], series.samples[series.first]
    if not a or not b or b.timestamp <= series.start or b.timestamp - a.timestamp > gap then return end
    local v, w = a[series.field], b[series.field]
    if not v or not w or v < 0 or w < 0 or v > limit or w > limit then return end
    return v + (w - v) * ((series.start - a.timestamp) / (b.timestamp - a.timestamp))
end

function timeline.series(samples, field, absolute)
    local last = samples[#samples]
    local finish = last and last.timestamp or 0
    if last and last.ageMs > gap then finish = finish + last.ageMs end
    local start = finish - window
    local first = 1
    while samples[first] and samples[first].timestamp < start do first = first + 1 end
    local series = {samples = samples, field = field, finish = finish, start = start, first = first}
    series.edge = leftValue(series, absolute and math.huge or 100)
    return series
end

function timeline.maximum(series, minimum)
    local maximum = math.max(minimum, series.edge or 0)
    for i = series.first, #series.samples do
        maximum = math.max(maximum, series.samples[i][series.field] or 0)
    end
    return maximum
end

function timeline.plot(series, width, top, bottom, maximum, drawSegment)
    local path, previous, drawn = {}, nil, false
    local function flush()
        if #path >= 2 then
            drawSegment(path)
            drawn = true
        end
        path, previous = {}, nil
    end
    local edge = series.edge
    if edge and edge <= maximum then
        path[1] = {op = "move", x = 0, y = bottom - (bottom - top) * edge / maximum}
        previous = series.start
    end
    for i = series.first, #series.samples do
        local point = series.samples[i]
        local v, t = point[series.field], point.timestamp
        local age = series.finish - t
        if not v or v < 0 or v > maximum or age < 0 then
            flush()
        else
            if previous and (t <= previous or t - previous > gap) then flush() end
            path[#path + 1] = {op = previous and "line" or "move",
                x = width * (1 - age / window), y = bottom - (bottom - top) * v / maximum}
            previous = t
        end
    end
    flush()
    return drawn
end

return timeline
