-- All placements share the same time window. A repaint or a sample from
-- another sensor must not move the right edge of this series.
local timeline = {}
local window, gap = 60000, 2500

function timeline.series(samples, field)
    local last = samples[#samples]
    local finish = last and last.timestamp or 0
    if last and last.ageMs > gap then finish = finish + last.ageMs end
    return {samples = samples, field = field, finish = finish}
end

function timeline.maximum(series, minimum)
    local maximum = minimum
    for _, point in ipairs(series.samples) do
        local age = series.finish - point.timestamp
        if age >= 0 and age <= window then
            maximum = math.max(maximum, point[series.field] or 0)
        end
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
    for _, point in ipairs(series.samples) do
        local v, t = point[series.field], point.timestamp
        local age = series.finish - t
        if not v or v < 0 or v > maximum or age < 0 or age > window then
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
