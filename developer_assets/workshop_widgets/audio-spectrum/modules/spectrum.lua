local M = {}

local MIN_BINS = 16
local MAX_BINS = 128
local BIN_STEP = 16
local DEFAULT_BINS = 64
local MIN_SENSITIVITY = 0.5
local MAX_SENSITIVITY = 3.0
local DEFAULT_SENSITIVITY = 1.5
local ATTACK = 0.62
local RELEASE = 0.18
local IDLE_MINIMUM = 0.018
local RANGE_ENERGY_PERCENTILE = 0.97
local RANGE_MINIMUM_FRACTION = 0.45
local RANGE_PADDING_FRACTION = 0.05
local RANGE_EXPAND = 0.55
local RANGE_CONTRACT = 0.04
local PREVIEW_PROFILE = {
    0.079, 0.151, 0.246, 0.412, 0.317, 0.603, 0.436, 0.785,
    0.523, 0.666, 0.388, 0.555, 0.333, 0.642, 0.452, 0.840,
    0.579, 0.714, 0.420, 0.603, 0.365, 0.515, 0.317, 0.666,
    0.476, 0.880, 0.626, 0.761, 0.444, 0.634, 0.373, 0.555,
    0.341, 0.690, 0.499, 0.809, 0.579, 0.658, 0.412, 0.523,
    0.333, 0.452, 0.285, 0.365, 0.198, 0.270, 0.143, 0.079,
}

local function finiteNumber(value, fallback)
    local number = tonumber(value)
    if not number or number ~= number or number == math.huge or
        number == -math.huge then
        return fallback
    end
    return number
end

function M.clamp(value, minimum, maximum, fallback)
    local number = finiteNumber(value, fallback or minimum)
    return math.max(minimum, math.min(maximum, number))
end

function M.binCount(value)
    local count = M.clamp(value, MIN_BINS, MAX_BINS, DEFAULT_BINS)
    count = math.floor((count + BIN_STEP / 2) / BIN_STEP) * BIN_STEP
    return math.max(MIN_BINS, math.min(MAX_BINS, count))
end

function M.sensitivity(value)
    return M.clamp(value, MIN_SENSITIVITY, MAX_SENSITIVITY,
        DEFAULT_SENSITIVITY)
end

function M.alignment(value)
    if value == "bottom" or value == "top" then return value end
    return "center"
end

function M.seriesPlan(value)
    local alignment = M.alignment(value)
    if alignment == "bottom" then
        return {
            renderer = "spectrum",
            minimum = 0,
            maximum = 1,
            negate = false,
            mirror = false,
        }
    end
    if alignment == "top" then
        return {
            renderer = "barChart",
            minimum = -1,
            maximum = 0,
            negate = true,
            mirror = false,
        }
    end
    return {
        renderer = "barChart",
        minimum = -1,
        maximum = 1,
        negate = false,
        mirror = true,
    }
end

function M.color(value, fallback)
    local default = finiteNumber(fallback, 0xFFFFFF)
    local color = finiteNumber(value, default)
    return math.floor(M.clamp(color, 0, 0xFFFFFF, default) + 0.5)
end

function M.zeroes(count)
    local result = {}
    for index = 1, M.binCount(count) do result[index] = 0 end
    return result
end

function M.adaptiveRange(values, previous)
    local source = type(values) == "table" and values or {}
    local length = #source
    if length == 0 then return 0 end
    local minimum = math.max(1,
        math.floor(length * RANGE_MINIMUM_FRACTION + 0.5))
    local before = math.floor(M.clamp(previous,
        minimum, length, length) + 0.5)
    local energy = 0
    local samples = {}
    for index = 1, length do
        local value = M.clamp(source[index], 0, 1, 0)
        samples[index] = value
        energy = energy + value * value
    end
    if energy <= 0.000001 then return before end

    local threshold = energy * RANGE_ENERGY_PERCENTILE
    local accumulated = 0
    local target = minimum
    for index = 1, length do
        accumulated = accumulated + samples[index] * samples[index]
        if accumulated >= threshold then
            target = index
            break
        end
    end
    target = math.max(minimum, math.min(length,
        target + math.ceil(length * RANGE_PADDING_FRACTION)))
    if math.abs(target - before) <= 1 then return target end
    local coefficient = target > before and
        RANGE_EXPAND or RANGE_CONTRACT
    return math.max(minimum, math.min(length,
        math.floor(before + (target - before) * coefficient + 0.5)))
end

function M.normalize(values, sensitivity, count, sourceLimit)
    local length = M.binCount(count)
    local gain = M.sensitivity(sensitivity)
    local source = type(values) == "table" and values or {}
    local sourceLength = #source
    local activeLength = sourceLength
    if sourceLimit ~= nil and sourceLength > 0 then
        activeLength = math.floor(M.clamp(sourceLimit,
            1, sourceLength, sourceLength) + 0.5)
    end
    local result = {}
    for index = 1, length do
        local value = 0
        if sourceLimit ~= nil and activeLength > 0 and
            activeLength < length then
            local position = length == 1 and 1 or 1 +
                (index - 1) * (activeLength - 1) / (length - 1)
            local left = math.max(1, math.floor(position))
            local right = math.min(activeLength, left + 1)
            local fraction = position - left
            local leftValue = M.clamp(source[left], 0, 1, 0)
            local rightValue = M.clamp(source[right], 0, 1, 0)
            value = leftValue + (rightValue - leftValue) * fraction
        elseif activeLength > length then
            local first = math.floor((index - 1) * activeLength / length) + 1
            local last = math.max(first,
                math.floor(index * activeLength / length))
            local total = 0
            local peak = 0
            for sourceIndex = first, last do
                local sample = M.clamp(source[sourceIndex], 0, 1, 0)
                total = total + sample
                peak = math.max(peak, sample)
            end
            value = peak * 0.65 + total / (last - first + 1) * 0.35
        else
            value = finiteNumber(source[index], 0)
        end
        result[index] = M.clamp(value * gain, 0, 1, 0)
    end
    return result
end

function M.smooth(previous, values, sensitivity, count, reset, sourceLimit)
    local target = M.normalize(values, sensitivity, count, sourceLimit)
    local source = type(previous) == "table" and previous or {}
    local result = {}
    for index = 1, #target do
        local before = reset and 0 or M.clamp(source[index], 0, 1, 0)
        local coefficient = target[index] >= before and ATTACK or RELEASE
        result[index] = M.clamp(
            before + (target[index] - before) * coefficient, 0, 1, 0)
    end
    return result
end

function M.display(values, count)
    local length = M.binCount(count)
    local source = type(values) == "table" and values or {}
    local result = {}
    for index = 1, length do
        result[index] = math.max(IDLE_MINIMUM,
            M.clamp(source[index], 0, 1, 0))
    end
    return result
end

function M.dockValues(values, count, length, scale)
    local requested = M.binCount(count)
    -- Keep the full frequency range while leaving room for readable gaps.
    local fitting = math.floor(length / (2 * scale * BIN_STEP)) * BIN_STEP
    local visible = math.min(requested, math.max(MIN_BINS, fitting))
    if visible < requested then values = M.normalize(values, 1, visible) end
    return M.display(values, visible)
end

function M.negate(values)
    local source = type(values) == "table" and values or {}
    local result = {}
    for index = 1, #source do
        result[index] = -M.clamp(source[index], 0, 1, 0)
    end
    return result
end

function M.preview(count, sensitivity)
    local length = M.binCount(count)
    local gain = M.sensitivity(sensitivity) / DEFAULT_SENSITIVITY
    local result = {}
    for index = 1, length do
        local position = 1 + (index - 1) *
            (#PREVIEW_PROFILE - 1) / math.max(1, length - 1)
        local left = math.max(1, math.floor(position))
        local right = math.min(#PREVIEW_PROFILE, left + 1)
        local fraction = position - left
        local value = PREVIEW_PROFILE[left] +
            (PREVIEW_PROFILE[right] - PREVIEW_PROFILE[left]) * fraction
        result[index] = M.clamp(value * gain,
            IDLE_MINIMUM, 0.88, IDLE_MINIMUM)
    end
    return result
end

function M.status(snapshot)
    if type(snapshot) ~= "table" then return "unavailable" end
    if snapshot.available and type(snapshot.value) == "table" then
        if snapshot.stale then return "stale" end
        if snapshot.value.silent then return "silent" end
        return "ready"
    end
    if snapshot.warmingUp then return "warming" end
    if snapshot.error == "permissionDenied" then return "permission" end
    if snapshot.error == "notPresent" then return "notPresent" end
    return "unavailable"
end

return M
