local ripples = { width = 144, height = 80, duration = 1.32 }
local WIDTH, HEIGHT = ripples.width, ripples.height
local CLEAR = string.char(0, 0, 0, 0)
local highlights, shadows = {}, {}
for alpha = 1, 255 do
    highlights[alpha] = string.char(241, 244, 222, alpha)
    shadows[alpha] = string.char(29, 68, 71, alpha)
end

function ripples.prepare()
    local pixels = {}
    for index = 1, WIDTH * HEIGHT do pixels[index] = CLEAR end
    return { samples = {}, pixels = pixels }
end

local function accumulate(samples, wave, progress, stepX, stepY)
    local radius = 3 + progress * 26
    local inner = math.max(0, radius - 6.65)
    local outer = radius + 1.25
    local fade = (1 - progress) ^ 0.65
    local centerX, centerY = wave.x * WIDTH + 0.5, wave.y * HEIGHT + 0.5
    local firstY = math.max(1, math.ceil(centerY - outer / stepY))
    local lastY = math.min(HEIGHT, math.floor(centerY + outer / stepY))
    local innerSquared, outerSquared = inner * inner, outer * outer
    for y = firstY, lastY do
        local dy = (y - centerY) * stepY
        local dySquared = dy * dy
        local reach = math.sqrt(math.max(0, outerSquared - dySquared)) / stepX
        local firstX = math.max(1, math.ceil(centerX - reach))
        local lastX = math.min(WIDTH, math.floor(centerX + reach))
        local row = (y - 1) * WIDTH
        for x = firstX, lastX do
            local dx = (x - centerX) * stepX
            local distanceSquared = dx * dx + dySquared
            if distanceSquared >= innerSquared then
                local offset = math.sqrt(distanceSquared) - radius
                local crest = 151 * math.max(0, 1 - math.abs(offset) / 1.25)
                local echo = 64 * math.max(0, 1 - math.abs(offset + 5) / 1.65)
                local trough = 96 * math.max(0, 1 - math.abs(offset + 1.55) / 1.4)
                local index = row + x
                samples[index] = (samples[index] or 0) + (crest + echo - trough) * fade
            end
        end
    end
    return firstY, lastY
end

function ripples.pixels(field, waves, time, pane, diameter)
    local samples, pixels = field.samples, field.pixels
    local stepX = 64 * pane.width / (diameter * WIDTH)
    local stepY = 64 * pane.height / (diameter * 0.46 * HEIGHT)
    local top, bottom = HEIGHT, 0
    for _, wave in ipairs(waves) do
        local progress = (time - wave.start) / ripples.duration
        if progress >= 0 and progress < 1 then
            local first, last = accumulate(samples, wave, progress, stepX, stepY)
            -- Include the neighboring pixels used by linear image sampling.
            top = math.min(top, math.max(0, first - 2))
            bottom = math.max(bottom, math.min(HEIGHT, last + 1))
        end
    end

    -- Convert the summed signed heights to color once, after cancellation.
    for index, height in pairs(samples) do
        local alpha = math.min(255, math.floor(math.abs(height) + 0.5))
        pixels[index] = (height >= 0 and highlights[alpha] or shadows[alpha]) or CLEAR
    end
    local rgba = table.concat(pixels)
    for index in pairs(samples) do
        pixels[index], samples[index] = CLEAR, nil
    end
    if top < bottom then return rgba, top / HEIGHT, bottom / HEIGHT end
    return rgba
end

return ripples
