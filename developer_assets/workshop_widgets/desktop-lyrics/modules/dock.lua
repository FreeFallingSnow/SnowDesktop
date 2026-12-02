local clock = module.require("modules/media_clock.lua")
local strings = module.require("modules/strings.lua")
local Text = module.require("modules/text_layout.lua")
local enabled = module.require("modules/visual.lua").enabled
local hasInkAlignment = widget.hasFeature("draw.text.inkAlignment")
local canHideFixedExtent = widget.hasFeature("settings.showWhen")

local M = {}
local DOT_INSET = 19 -- Logical pixels reserved at each end when three dots fit.
local MIN_FIXED_EXTENT = 48
local MAX_FIXED_EXTENT = 480

function M.addSettings(fields, labels)
    fields[#fields + 1] = {
        key = "dockDots", type = "bool", label = labels.dock_dots, default = true,
        agentDescription = "Shows three faint dots at each end of the Dock lyric when there is room for them. Turning this off also removes their allowance in adaptive size mode. Lyric highlighting follows the playback timeline.",
    }
    fields[#fields + 1] = {
        key = "dockAlignment", type = "select", label = labels.dock_alignment, default = "center",
        options = {"left", "center", "right"},
        optionLabels = {labels.align_left, labels.align_center, labels.align_right},
        agentDescription = "Aligns the lyric and placeholder to the physical left, center or right of their available Dock area. On a vertical Dock this moves the upright text across the bar.",
    }
    fields[#fields + 1] = {
        key = "dockSizeMode", type = "select", label = labels.dock_sizing, default = "fixed",
        options = {"fixed", "adaptive"}, optionLabels = {labels.dock_fixed, labels.dock_adaptive},
        agentDescription = "Controls the Dock slot width on a horizontal bar and its height on a vertical bar. Fixed keeps the size steady as lyrics change. Adaptive fits the current lyric or placeholder within the default size limit, so other Dock items may move between lines.",
    }
    fields[#fields + 1] = {
        key = "dockFixedExtent", type = "int", label = labels.dock_fixed_extent, default = 0,
        min = 0, max = MAX_FIXED_EXTENT, step = 4,
        showWhen = canHideFixedExtent and {key = "dockSizeMode", operator = "equals", value = "fixed"} or nil,
        agentDescription = "Fixed Dock width (horizontal) or height (vertical), in logical pixels. Zero uses the default derived from Dock thickness. Positive values below 48 use 48, up to a maximum of 480. Used only with Fixed sizing.",
    }
end

local function dockContent(m)
    local timeline = (m.preview or m.mediaValid) and m.clock
    local media = timeline and (clock.position(timeline, time.monotonic()) -
        (tonumber(storage.get("offset")) or 0) - (m.client.offset or 0))
    if m.status == "ready" and media and #m.client.lines > 0 then
        local line = m.client.lines[clock.index(m.client.lines, media)]
        if line then
            if m.dockLineText ~= line.text then
                m.dockLineText = line.text
                m.dockLabel = line.text:gsub("[%c]+", " ")
            end
            return m.dockLabel, line, media
        end
        return l10n.tr("lua_widget.desktop_lyrics.instrumental")
    end
    if enabled("hideIdlePlaceholder", false) and not m.playbackActive then return nil end
    local c = strings()
    return ((c[m.status] or c.waiting):gsub("[%c]+", " "))
end

local function dockMetrics(thickness, scale, vertical)
    local padding = math.min(6 * scale, thickness * 0.12)
    local inner = thickness - 2 * padding
    local preferred = 14 * scale * (tonumber(storage.get("textScale")) or 100) / 100
    if vertical then
        return padding, math.max(1, math.min(preferred, inner * 0.68))
    end
    local multiline = thickness >= 44 * scale
    local font = math.min(preferred, thickness * 0.52, inner * (multiline and 0.35 or 0.74))
    return padding, math.max(1, font), multiline
end

local function textLayout(m, label, line, font, width, vertical)
    local estimate = enabled("estimateWordTiming", true)
    local key = vertical and "vertical" or "horizontal"
    m.dockLyrics = m.dockLyrics or {}
    local entry = m.dockLyrics[key]
    if entry and entry.label == label and entry.line == line and entry.font == font and
        entry.width == width and entry.estimate == estimate then return entry.layout end

    local block = vertical and Text.vertical(label, font) or Text.wrap(label, font, width, draw.measureText)
    if line then
        local words = estimate and Text.estimateWords(line) or line.words
        block.timed = Text.words(block, {text = label, words = words}, draw.measureText)
    end
    for _, row in ipairs(block.rows) do
        if vertical and block.hasWords then
            local measured = draw.measureText(row.text, font, 0, true)
            if measured.width + 1 > width then
                row.font = math.max(1, font * width / (measured.width + 1))
            end
        end
        if not hasInkAlignment then
            local measured = draw.measureText(row.text, row.font or font, 0, true)
            row.inkHeight = measured.height
            if vertical then row.width = measured.width end
        end
    end
    m.dockLyrics[key] = {label = label, line = line, font = font, width = width, estimate = estimate, layout = block}
    return block
end

local function singleLineWidth(m, label, font)
    local cached = m.dockSingleLine
    if cached and cached.label == label and cached.font == font then return cached.width end
    local width = math.ceil(draw.measureText(label, font, 0, true).width)
    m.dockSingleLine = {label = label, font = font, width = width}
    return width
end

local function horizontalExtent(m, label, font, scale)
    local width = singleLineWidth(m, label, font)
    if width == 0 then return 0 end
    return width + math.max(scale, font / 16)
end

function M.size(context, m)
    local vertical = context.orientation == "vertical"
    local scale = context.dpi.scaleX
    local thickness = vertical and context.pixelSize.width or context.pixelSize.height
    local logicalThickness = thickness / scale
    local default = vertical and math.min(148, math.max(72, logicalThickness * 3)) or
        math.min(224, math.max(104, logicalThickness * 4))
    if storage.get("dockSizeMode") ~= "adaptive" then
        local extent = tonumber(storage.get("dockFixedExtent")) or 0
        if extent <= 0 then return default end
        return math.min(MAX_FIXED_EXTENT, math.max(MIN_FIXED_EXTENT, extent))
    end

    local label, line = dockContent(m)
    local minimum = math.min(default, math.max(MIN_FIXED_EXTENT, logicalThickness))
    if not label then return minimum end
    local padding, font = dockMetrics(thickness, scale, vertical)
    local extent
    if vertical then
        local block = textLayout(m, label, line, font, thickness - 2 * padding, true)
        extent = #block.rows * block.lineHeight
    else
        extent = horizontalExtent(m, label, font, scale)
        if extent == 0 and label ~= "" then return default end
    end
    local dotAllowance = enabled("dockDots", true) and DOT_INSET or 0
    return math.min(default, math.max(minimum, math.ceil((extent + 2 * padding) / scale + 2 * dotAllowance)))
end

local function fraction(media, start, finish)
    if media >= finish then return 1 end
    if media <= start then return 0 end
    return (media - start) / (finish - start)
end

local function segmentProgress(segment, media)
    local word = segment.word
    local duration = word.finish - word.start
    return fraction(media, word.start + duration * segment.from, word.start + duration * segment.to)
end

local function firstVisibleRow(block, line, media, capacity)
    if not line or not media or #block.rows <= capacity then return 1 end
    if not block.timed then
        local pageCount = math.ceil(#block.rows / capacity)
        local page = math.min(pageCount - 1, math.floor(fraction(media, line.start, line.finish) * pageCount))
        return 1 + page * capacity
    end
    local first = 1
    for row = capacity + 1, #block.rows, capacity do
        for index = row, math.min(#block.rows, row + capacity - 1) do
            local segments = block.rows[index].segments
            local segment = segments and segments[1]
            if segment then
                local word = segment.word
                if media < word.start + (word.finish - word.start) * segment.from then return first end
                first = row
                break
            end
        end
    end
    return first
end

local function alignment()
    local value = storage.get("dockAlignment")
    if value == "left" then return 0, "start" end
    if value == "right" then return 1, "end" end
    return 0.5, "center"
end

local function insetForDots(available, used, scale)
    local inset = DOT_INSET * scale
    return used > 0 and available >= used + 2 * inset and inset or 0
end

local function drawDots(vertical, center, start, finish, scale, color)
    for i = 0, 2 do
        local distance = (2 + i * 4.5) * scale
        local radius = (0.8 + i * 0.35) * scale
        local opacity = 0.18 + i * 0.08
        if vertical then
            draw.circle(center, start + distance, radius, color, opacity)
            draw.circle(center, finish - distance, radius, color, opacity)
        else
            draw.circle(start + distance, center, radius, color, opacity)
            draw.circle(finish - distance, center, radius, color, opacity)
        end
    end
end

local function paintRow(row, font, style, x, y, width, height, media)
    local rowWidth = math.min(width, row.width)
    local left = x + (width - rowWidth) * style.align
    local function paint(ink, alpha)
        if hasInkAlignment then
            draw.text(left + rowWidth / 2, y + height / 2, row.text, font, ink, width,
                true, true, height, alpha, nil, {x = "center", y = "center"})
        else
            draw.text(left, y + math.max(0, (height - row.inkHeight) / 2),
                row.text, font, ink, width, true, true, height, alpha)
        end
    end
    local segments = row.segments
    paint(style.color, segments and #segments > 0 and 0.55 or 0.82)
    if not media or not segments then return end
    local sung = 0
    for _, segment in ipairs(segments) do
        local part = segmentProgress(segment, media)
        if part > 0 then sung = math.max(sung, segment.x1 + (segment.x2 - segment.x1) * part) end
    end
    if sung > 0 then
        draw.pushClip(left - 1, y, math.min(sung, width) + 1, height)
        paint(style.accent, 1)
        draw.popClip()
    end
end

local function paintGlyph(row, font, style, x, y, width, height, media)
    local cy = y + height / 2
    local function paint(ink, alpha)
        if hasInkAlignment then
            draw.text(x + width * style.align, cy, row.text, font, ink, width, true, true,
                nil, alpha, nil, {x = style.anchor, y = "center"})
        else
            local left = x + math.max(0, width - row.width) * style.align
            draw.text(left, cy - row.inkHeight / 2, row.text, font, ink, width, true, true, nil, alpha)
        end
    end
    local timed = media and #row.segments > 0
    paint(style.color, timed and 0.55 or 0.82)
    if not timed then return end
    local progress = 0
    for _, segment in ipairs(row.segments) do
        progress = math.max(progress, segmentProgress(segment, media))
    end
    if progress > 0 then
        draw.pushClip(x, y, width, height * progress)
        paint(style.accent, 1)
        draw.popClip()
    end
end

local function renderVertical(m, label, line, media, padding, width, height, font, style)
    font = math.min(font, math.max(1, height * 0.72))
    local block = textLayout(m, label, line, font, width, true)
    local inset = style.dots and insetForDots(height, #block.rows * block.lineHeight, style.scale) or 0
    local cellWidth = block.hasWords and width or math.min(width, font * 1.42)
    local textHeight = height - 2 * inset
    local cellHeight = math.min(textHeight, block.lineHeight)
    local rows = math.max(1, math.floor(textHeight / cellHeight))
    local columns = math.max(1, math.min(2, math.floor(width / cellWidth)))
    local capacity = rows * columns
    local first = firstVisibleRow(block, line, media, capacity)
    local count = math.min(#block.rows - first + 1, capacity)
    if count <= 0 then return end
    local columnCount = math.ceil(count / rows)
    local columnRows = math.ceil(count / columnCount)
    local left = padding + (width - columnCount * cellWidth) * style.align
    local top = padding + (height - columnRows * cellHeight) / 2
    local ellipsis
    if not line and #block.rows > capacity then
        ellipsis = {text = "…", segments = {}}
        if not hasInkAlignment then
            local measured = draw.measureText(ellipsis.text, font, 0, true)
            ellipsis.width, ellipsis.inkHeight = measured.width, measured.height
        end
    end

    draw.pushClip(padding, padding + inset, width, textHeight)
    for i = 0, count - 1 do
        local x = left + (columnCount - 1 - math.floor(i / columnRows)) * cellWidth
        local y = top + (i % columnRows) * cellHeight
        local row = i == count - 1 and ellipsis or block.rows[first + i]
        paintGlyph(row, row.font or font, style, x, y, cellWidth, cellHeight, media)
    end
    draw.popClip()
    if inset > 0 then
        local glyphWidth = math.min(width, font)
        local center = padding + (width - glyphWidth) * style.align + glyphWidth / 2
        drawDots(true, center, padding, padding + height, style.scale, style.color)
    end
end

local function renderHorizontal(m, label, line, media, padding, width, height, font, multiline, style)
    local inset = style.dots and insetForDots(width, horizontalExtent(m, label, font, style.scale), style.scale) or 0
    local textWidth = width - 2 * inset
    local x = padding + inset
    local block = textLayout(m, label, line, font, textWidth, false)
    local lineHeight = math.min(height, block.lineHeight)
    local capacity = multiline and math.max(1, math.floor(height / lineHeight)) or 1
    local first = firstVisibleRow(block, line, media, capacity)
    local count = math.min(#block.rows - first + 1, capacity)
    if count <= 0 then return end
    local top = padding + (height - count * lineHeight) / 2
    draw.pushClip(x, padding, textWidth, height)
    for i = 1, count do
        paintRow(block.rows[first + i - 1], font, style,
            x, top + (i - 1) * lineHeight, textWidth, lineHeight, media)
    end
    draw.popClip()
    if inset > 0 then
        drawDots(false, padding + height / 2, padding, padding + width, style.scale, style.color)
    end
end

function M.render(context, m)
    local w, h = layout.width(), layout.height()
    local label, line, media = dockContent(m)
    interaction.region({key = "lyrics.dock", shape = {type = "rect", x = 0, y = 0, width = w, height = h},
        events = {contextMenu = {id = "lyrics.menu", scope = "component"}},
        accessibility = {role = "text", label = label or l10n.tr("lua_widget.desktop_lyrics.name")}})
    if not label then return end

    local vertical = context.orientation == "vertical"
    local scale = context.dpi.scaleX
    local padding, font, multiline = dockMetrics(vertical and w or h, scale, vertical)
    local width, height = w - 2 * padding, h - 2 * padding
    if width < 1 or height < 1 then return end

    local light = widget.theme().contentTheme == 1
    local align, anchor = alignment()
    local style = {color = light and 0x142235 or 0xFFFFFF, accent = light and 0x0759A6 or 0x9EDEFF,
        align = align, anchor = anchor, scale = scale, dots = enabled("dockDots", true)}
    if vertical then
        renderVertical(m, label, line, media, padding, width, height, font, style)
    else
        renderHorizontal(m, label, line, media, padding, width, height, font, multiline, style)
    end
end

return M
