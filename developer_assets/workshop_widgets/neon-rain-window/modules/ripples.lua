local ripples = { width = 168, height = 104, duration = 1.32 }
local WIDTH, HEIGHT = ripples.width, ripples.height
local CLEAR = string.char(0, 0, 0, 0)
local highlights, shadows = {}, {}
for alpha = 1, 255 do
    highlights[alpha] = string.char(241, 212, 186, alpha)
    shadows[alpha] = string.char(38, 49, 67, alpha)
end

local shoreFade = {}
for y = 1, HEIGHT do
    local coverage = math.min(1, (y - 1) / 6)
    shoreFade[y] = coverage * coverage * (3 - 2 * coverage)
end

function ripples.prepare()
    local pixels = {}
    for index = 1, WIDTH * HEIGHT do pixels[index] = CLEAR end
    return { samples = {}, pixels = pixels, profile = {} }
end

local function accumulate(field, wave, progress, pane, diameter)
    local samples, profile = field.samples, field.profile
    local size = diameter * (0.63 + wave.y * 0.37)
    local stepX = 64 * pane.width / (size * WIDTH)
    local stepY = 64 * pane.height / (size * (0.31 + wave.y * 0.13) * HEIGHT)
    local radius = 3 + progress * 26
    local inner = math.max(0, radius - 6.65)
    local spacing = math.max(stepX, stepY)
    local crestWidth = math.max(1.35, math.min(2.25, spacing * 0.62))
    local troughWidth = math.max(1.45, math.min(2.25, spacing * 0.57))
    local outer = radius + crestWidth
    local fade = (1 - progress) ^ 0.65
    local centerX, centerY = wave.x * WIDTH + 0.5, wave.y * HEIGHT + 0.5
    local firstY = math.max(1, math.ceil(centerY - outer / stepY))
    local lastY = math.min(HEIGHT, math.floor(centerY + outer / stepY))
    local innerSquared, outerSquared = inner * inner, outer * outer
    for bin = math.floor(inner * 8 + 0.5), math.floor(outer * 8 + 0.5) do
        local offset = bin / 8 - radius
        local crest = 151 * math.max(0, 1 - math.abs(offset) / crestWidth)
        local echo = 64 * math.max(0, 1 - math.abs(offset + 5) / 1.65)
        local trough = 96 * math.max(0, 1 - math.abs(offset + 1.55) / troughWidth)
        profile[bin] = (crest + echo - trough) * fade
    end
    for y = math.max(2, firstY), lastY do
        local dy = (y - centerY) * stepY
        local dySquared = dy * dy
        local reach = math.sqrt(math.max(0, outerSquared - dySquared)) / stepX
        local firstX = math.max(1, math.ceil(centerX - reach))
        local lastX = math.min(WIDTH, math.floor(centerX + reach))
        local row = (y - 1) * WIDTH
        for x = firstX, lastX do
            local dx = (x - centerX) * stepX
            local distanceSquared = dx * dx + dySquared
            if distanceSquared >= innerSquared and distanceSquared <= outerSquared then
                local bin = math.floor(math.sqrt(distanceSquared) * 8 + 0.5)
                local index = row + x
                samples[index] = (samples[index] or 0) + profile[bin]
            end
        end
    end
end

function ripples.pixels(field, waves, time, pane, diameter)
    local samples, pixels = field.samples, field.pixels
    for _, wave in ipairs(waves) do
        local progress = (time - wave.start) / ripples.duration
        if progress >= 0 and progress < 1 then
            accumulate(field, wave, progress, pane, diameter)
        end
    end

    -- Convert the summed signed heights to color once, after cancellation.
    for index, height in pairs(samples) do
        local coverage = shoreFade[math.floor((index - 1) / WIDTH) + 1]
        local alpha = math.min(255, math.floor(math.abs(height) * coverage + 0.5))
        pixels[index] = (height >= 0 and highlights[alpha] or shadows[alpha]) or CLEAR
    end
    local rgba = table.concat(pixels)
    for index in pairs(samples) do
        pixels[index], samples[index] = CLEAR, nil
    end
    return rgba
end

return ripples
