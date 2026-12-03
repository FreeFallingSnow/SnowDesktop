local daylight = {}
local CYCLE_MS = 20 * 60 * 1000
local DAY_MINUTES, DAY_SECONDS = 24 * 60, 24 * 60 * 60
local START_MINUTE = 18 * 60

-- Atlas order: night, dawn, day, dusk.
local stops = {
    { minute = 0, tile = 1, light = 0.42 },
    { minute = 4 * 60, tile = 1, light = 0.42 },
    { minute = 6 * 60, tile = 2, light = 0.80 },
    { minute = 8 * 60, tile = 3, light = 1.12 },
    { minute = 16 * 60, tile = 3, light = 1.12 },
    { minute = START_MINUTE, tile = 4, light = 1 },
    { minute = 21 * 60, tile = 1, light = 0.42 },
    { minute = DAY_MINUTES, tile = 1, light = 0.42 },
}

function daylight.cycleMinute(elapsedMs)
    local seconds = (math.max(0, elapsedMs) % CYCLE_MS) * DAY_SECONDS // CYCLE_MS
    return (START_MINUTE + seconds / 60) % DAY_MINUTES
end

function daylight.localMinute(parts)
    return parts.hour * 60 + parts.min + parts.sec / 60
end

function daylight.clockMinute(value)
    if type(value) ~= "string" then return end
    local hours, minutes = value:match("^(%d%d):(%d%d)$")
    local hour, minute = tonumber(hours), tonumber(minutes)
    if hour and minute and hour < 24 and minute < 60 then return hour * 60 + minute end
end

function daylight.appearance(minute)
    for index = 2, #stops do
        local nextStop = stops[index]
        if minute < nextStop.minute then
            local stop = stops[index - 1]
            if stop.tile == nextStop.tile then return stop.tile, stop.tile, 0, stop.light end
            local offset = (minute - stop.minute) / (nextStop.minute - stop.minute)
            local fade = offset * offset * (3 - 2 * offset)
            return stop.tile, nextStop.tile, fade, stop.light + (nextStop.light - stop.light) * fade
        end
    end
    return 1, 1, 0, 0.42
end

return daylight
