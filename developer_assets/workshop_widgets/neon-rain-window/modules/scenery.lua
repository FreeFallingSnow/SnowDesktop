local scene = {}
local SIZE, CORNER = 192, 36
local EDGE = SIZE - CORNER
local SPAN = SIZE - CORNER * 2

local lakeLight = {
    { 0, 0xDFDEBE },
    { 0.17, 0x91B9AD },
    { 0.43, 0x4B8594 },
    { 0.73, 0xAEC8C1 },
    { 1, 0x355C65 },
}

function scene.drawFrame(atlas, width, height, frame)
    -- Extend the straight sections under the corner tiles.
    local start = frame - 1
    local spanWidth, spanHeight = width - start * 2, height - start * 2
    draw.imageRegion(atlas, CORNER, 0, SPAN, CORNER, start, 0, spanWidth, frame)
    draw.imageRegion(atlas, CORNER, EDGE, SPAN, CORNER, start, height - frame, spanWidth, frame)
    draw.imageRegion(atlas, 0, CORNER, CORNER, SPAN, 0, start, frame, spanHeight)
    draw.imageRegion(atlas, EDGE, CORNER, CORNER, SPAN, width - frame, start, frame, spanHeight)
    draw.imageRegion(atlas, 0, 0, CORNER, CORNER, 0, 0, frame, frame)
    draw.imageRegion(atlas, EDGE, 0, CORNER, CORNER, width - frame, 0, frame, frame)
    draw.imageRegion(atlas, 0, EDGE, CORNER, CORNER, 0, height - frame, frame, frame)
    draw.imageRegion(atlas, EDGE, EDGE, CORNER, CORNER, width - frame, height - frame, frame, frame)
end

function scene.drawAir(atlas, pane, shoreline, seconds)
    local skyHeight = math.max(1, shoreline - pane.y)
    local mistHeight = math.min(50, skyHeight * 0.25)
    local mistDrift = math.sin(seconds * 0.23) * 0.12
    draw.imageRegion(atlas, 192, 28, 192, 36, pane.x + pane.width * (0.04 + mistDrift),
        shoreline - mistHeight * 0.86, pane.width * 0.70, mistHeight, 0.54)
    draw.imageRegion(atlas, 192, 28, 192, 36, pane.x + pane.width * (0.48 - mistDrift),
        shoreline - mistHeight * 0.68, pane.width * 0.68, mistHeight, 0.33)

    local birdSize = math.min(30, math.min(pane.width, pane.height) * 0.096)
    local lead = (seconds * 24 + pane.width * 0.72) % (pane.width + birdSize * 6) - birdSize * 2
    for index = 0, 3 do
        local phase = seconds * 6.2 + index * 0.57
        local wing = math.floor(phase) % 4
        local x = pane.x + lead - index * birdSize * 0.98
        local y = pane.y + skyHeight * (0.18 + index * 0.048) + math.sin(phase * 0.38) * birdSize * 0.24
        local size = birdSize * (1 - index * 0.105)
        draw.imageRegion(atlas, 192 + wing * 36, 0, 36, 24, x, y, size, size * 0.66, 0.83)
    end
end

local function drawReflectionBands(lake, crop, width, height, shoreRow, seconds)
    local firstRow = math.max(shoreRow, crop.y)
    local lastRow = crop.y + crop.height
    local waterRows = lastRow - firstRow
    if waterRows < 2 then return end

    local scale = height / crop.height
    local count = math.min(17, waterRows)
    for index = 1, count do
        local depth = index / count
        local top = firstRow + math.floor(waterRows * (index - 1) / count)
        local bottom = firstRow + math.floor(waterRows * depth)
        local bandHeight = bottom - top
        local phase = seconds * (1.65 + depth) - depth * 10
        local offset = math.floor(math.sin(phase) * (1.3 + 8 * depth * depth) + 0.5)
        if offset ~= 0 then
            local sourceY = math.max(firstRow, math.min(lastRow - bandHeight, top + offset))
            draw.imageRegion(lake, crop.x, sourceY, crop.width, bandHeight,
                0, (top - crop.y) * scale, width, bandHeight * scale)
        end
    end
end

local function drawWaterDetails(atlas, pane, seconds)
    for index = 1, 15 do
        local depth = 0.08 + ((index * 37) % 81) / 100
        local phase = seconds * (0.68 + depth * 0.48) + index * 1.9
        local x = pane.x + pane.width * (0.12 + ((index * 29) % 70) / 100)
            + math.sin(phase) * pane.width * 0.015
        local y = pane.y + depth * pane.height
        local length = pane.width * (0.023 + depth * 0.060)
        local opacity = (0.5 + 0.5 * math.sin(phase)) * (0.13 + depth * 0.17)
        draw.line(x, y, x + length, y, 0.85, 0xECEEDD, opacity)
    end
    local size = math.min(pane.width * 0.055, pane.height * 0.20, 22)
    for index = 0, 2 do
        local drift = seconds * (3.6 + index * 1.2)
        local x = pane.x + (pane.width * (0.16 + index * 0.31) + drift) % (pane.width + size) - size / 2
        local y = pane.y + pane.height * (0.65 + 0.12 * index) + math.sin(seconds + index * 2.6) * size * 0.12
        local leaf = math.floor(seconds * 1.7 + index) % 4
        draw.imageRegion(atlas, 192 + leaf * 20, 70, 20, 12, x, y, size, size * 0.6, 0.83)
    end
end

function scene.drawLake(lake, atlas, crop, width, height, pane, shoreRow, seconds)
    drawReflectionBands(lake, crop, width, height, shoreRow, seconds)
    local tint = 0.16 + math.sin(seconds * 0.48) * 0.06
    draw.gradientRect(pane.x, pane.y, pane.width, pane.height, lakeLight, "vertical", 0, tint)
    drawWaterDetails(atlas, pane, seconds)
end

local reedSpacings = { 0, 0.054, 0.119, 0.24, 0.287, 0.44, 0.595 }
local reedHeights = { 0.62, 0.95, 0.54, 0.79, 0.47, 0.66, 0.38 }

local function paintReedBank(pane, bankX, direction, seconds, density)
    local height = math.min(pane.height * 0.82, pane.width * 0.22)
    local ground = pane.y + pane.height + 2
    local stalks, leaves = {}, {}
    for index = 1, density do
        local x = bankX + direction * height * reedSpacings[index]
        local length = height * reedHeights[index]
        local wind = math.sin(seconds * 1.6 + index * 0.64) * 0.10
        local bend = (index % 3 == 0) and -0.13 or 0.22
        local sway = (bend + wind) * length * direction
        local top = ground - length
        stalks[#stalks + 1] = { op = "move", x = x, y = ground }
        stalks[#stalks + 1] = { op = "cubic", x1 = x, y1 = ground - length * 0.36,
            x2 = x + sway * 0.19, y2 = top + length * 0.18, x = x + sway, y = top }
        local lower = ground - length * 0.31
        local upper = ground - length * 0.67
        local bladeDirection = (index % 3 == 1) and direction or -direction
        local tip = x + bladeDirection * length * (0.19 + 0.025 * index)
        leaves[#leaves + 1] = { op = "move", x = x, y = lower }
        leaves[#leaves + 1] = { op = "quadratic", x1 = tip + sway * 0.35, y1 = lower - length * 0.30, x = tip, y = upper }
        leaves[#leaves + 1] = { op = "quadratic", x1 = tip - length * bladeDirection * 0.12,
            y1 = upper + length * 0.23, x = x, y = lower }
        leaves[#leaves + 1] = { op = "close" }
        if index == 2 or index == 4 or index == 6 then
            draw.line(x + sway, top + length * 0.03, x + sway * 1.11, top - length * 0.075,
                math.max(1.25, length * 0.061), 0x6F5940, 0.89)
        end
    end
    draw.path(leaves, { fillColor = 0x33443A, alpha = 0.87 })
    draw.path(stalks, { strokeColor = 0x445745, thickness = math.max(0.8, height * 0.022), alpha = 0.9 })
end

function scene.drawReeds(pane, seconds)
    if pane.width <= 12 or pane.height <= 12 then return end
    paintReedBank(pane, pane.x + pane.width * 0.025, 1, seconds, 7)
    paintReedBank(pane, pane.x + pane.width * 0.98, -1, seconds + 1.3, 6)
end

return scene
