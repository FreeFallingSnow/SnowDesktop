-- Match the built-in Media Controls bar geometry while keeping this package self-contained.
local M = {statusGlyph = utf8.char(0xE854)}
local titleStart = "aurora.dock.title.start"

local function option(key, label, item)
    return {key=key, label=label, type="bool", default=true,
        agentDescription="Shows " .. item .. " in the Dock, status bar and status panel where space permits. The desktop player is unchanged."}
end

M.fields = {
    option("showArtwork", l10n.tr("workshop.aurora_player.show_artwork"), "the record and cover"),
    option("showTitle", l10n.tr("workshop.aurora_player.show_title"), "the track title"),
    option("showPrevious", l10n.tr("workshop.aurora_player.show_previous"), "the previous-track button"),
    option("showPlayPause", l10n.tr("workshop.aurora_player.show_play_pause"), "the play/pause button"),
    option("showNext", l10n.tr("workshop.aurora_player.show_next"), "the next-track button"),
}

local function displays(key)
    local value = storage.get(key)
    return value ~= "0" and value ~= false and value ~= 0
end

function M.displayMenu()
    local options = {}
    for _, field in ipairs(M.fields) do
        options[#options+1] = {id="display."..field.key, label=field.label, checked=displays(field.key)}
    end
    return {label=l10n.tr("workshop.aurora_player.display"), icon=utf8.char(0xE5F2),
        iconFont="fluent", children=options}
end

function M.event(model, value)
    if value.kind == "schedule" and value.id == titleStart then
        if model.dockTitle then model.dockTitle.ready = true end
        widget.invalidate()
        return true
    elseif value.kind == "visibility" and not value.visible then
        model.dockTitle = nil
    elseif value.kind == "action" then
        for _, field in ipairs(M.fields) do
            if value.id == "display."..field.key then
                storage.set(field.key, displays(field.key) and "0" or "1")
                widget.invalidate()
                return true
            end
        end
    end
end

function M.dispose()
    schedule.cancel(titleStart)
end

local function barButtons(track, glyphs)
    local buttons = {}
    local function add(id, glyph, label, allowed)
        buttons[#buttons+1] = {id=id, glyph=glyph, label=label, enabled=track.permitted and allowed}
    end
    if displays("showPrevious") then
        add("media.previous", glyphs.previous, l10n.tr("workshop.aurora_player.previous"), track.controls.canPrevious)
    end
    if displays("showPlayPause") then
        add("media.toggle", track.playing and glyphs.pause or glyphs.play,
            track.playing and l10n.tr("workshop.aurora_player.pause") or l10n.tr("workshop.aurora_player.play"),
            track.controls.canPlayPause)
    end
    if displays("showNext") then
        add("media.next", glyphs.next, l10n.tr("workshop.aurora_player.next"), track.controls.canNext)
    end
    return buttons
end

local function registerBarInteraction(width, height, inlineControls, track)
    local events = {contextMenu={id="media.menu", scope="component"}}
    if inlineControls then events.click = {id="media.inline"} end
    if not track.playing then events.doubleClick = {id="launcher.open"} end
    local tip = track.artist ~= "" and track.title .. "\n" .. track.artist or track.title
    interaction.region({
        key="aurora.surface", shape={type="rect",x=0,y=0,width=width,height=height},
        events=events, tooltip=#tip <= 4096 and tip or nil,
        accessibility={role="group",label=l10n.tr("workshop.aurora_player.name")},
    })
end

local function disc(track, x, y, size, colors, glyph)
    local radius = size * 0.5
    draw.circle(x, y, radius, colors.groove, 0.75)
    draw.circle(x, y, radius * 0.94, colors.record, 1)
    local label = size * 0.76
    if track.artwork then
        draw.imageFit(track.artwork, x-label/2, y-label/2, label, label,
            "cover", "center", 1, "linear", 0, 0.5, 0.5, label/2)
    else
        draw.circle(x, y, label/2, colors.cover, 1)
        draw.glyph(glyph, x, y, label*0.36, 0xFFFFFF, "fa")
    end
end

local function drawButton(id, glyph, label, enabled, x, y, size, colors)
    local key = "bar." .. id
    local primary = id == "media.toggle"
    local hovered = enabled and interaction.isHovered(key)
    local pressed = enabled and interaction.isPressed(key)
    local alpha = pressed and 0.60 or hovered and 0.80 or 1
    if primary or hovered then
        draw.circle(x, y, size*0.49, colors.button, primary and (enabled and alpha or 0.16) or 0.18)
    end
    local ink = primary and enabled and colors.buttonText or colors.primary
    draw.glyph(glyph, x, y, size * (primary and 0.48 or 0.54), ink, "fa",
        enabled and alpha or 0.38)
    if not enabled then return end
    interaction.region({
        key = key, cursor = "hand", tooltip = label,
        shape = {type="rect", x=x-size/2, y=y-size/2, width=size, height=size},
        events = { click = {id=id}, contextMenu = {id="media.menu", scope="component"} },
        accessibility = {role="button", label=label},
    })
end

local function barInsets(thickness, scale)
    local padding = math.min(math.max(scale, thickness * 0.12), 7 * scale)
    local gap = math.min(math.max(scale, thickness * 0.08), 5 * scale)
    return padding, gap, math.max(1, thickness - 2 * padding)
end

local lastBarLabel
local function measureBarLabel(text, font, bold)
    if not lastBarLabel or lastBarLabel.text ~= text or lastBarLabel.font ~= font or
        lastBarLabel.bold ~= bold then
        local metrics = draw.measureText(text, font, 0, bold)
        if metrics.width <= 0 then return metrics end
        lastBarLabel = {text = text, font = font, bold = bold, metrics = metrics}
    end
    return lastBarLabel.metrics
end

local function textWidth(text, font, bold, maximum, scale)
    local measured = measureBarLabel(text, font, bold)
    return math.min(maximum, math.ceil(measured.width + 2 * scale))
end

local function drawCenteredLabel(centerX, centerY, text, font, color, width, bold)
    if width < 1 then return end
    draw.text(centerX, centerY, text, font, color, width, bold, true,
        nil, nil, nil, { x = "center", y = "center" })
end

local function controlsLength(count, size, gap)
    return count > 0 and (count * size + (count - 1) * gap) or 0
end

local function drawBarButton(button, x, y, size, palette)
    drawButton(button.id, button.glyph, button.label, button.enabled, x+size/2, y+size/2, size, palette)
end

local function drawBarControls(buttons, x, y, size, gap, vertical, palette)
    if size < 1 then return end
    for index, button in ipairs(buttons) do
        local offset = (index - 1) * (size + gap)
        drawBarButton(button,
            x + (vertical and 0 or offset), y + (vertical and offset or 0),
            size, palette)
    end
end

local function verticalControls(usable, scale, button, gap, count)
    if count <= 1 then
        return "row", controlsLength(count, button, gap), button
    end
    local rowButton = math.min(button, (usable - (count - 1) * gap) / count)
    if rowButton >= (count == 3 and 24 or 20) * scale then
        return "row", rowButton, rowButton
    end
    local skipButton = math.min(button * 0.8, (usable - gap) / 2)
    if count == 3 and skipButton >= 16 * scale then
        return "split", button + gap + skipButton, button, skipButton
    end
    return "stack", controlsLength(count, button, gap), button
end

local function drawDockTitle(context, model, title, x, y, width, height, font, color)
    if width < 1 then return end
    local measured = measureBarLabel(title, font, true)
    if measured.width > width and #title <= 4096 then
        local scale = context.dpi.scaleX
        local scroll = model.dockTitle
        if not scroll or scroll.title ~= title then
            model.dockTitleRevision = (model.dockTitleRevision or 0) + 1
            scroll = {title = title, key = "title." .. model.dockTitleRevision,
                ready = context.preview}
            model.dockTitle = scroll
            if not scroll.ready then schedule.after(titleStart, 800) end
        end
        if scroll.ready then
            draw.marqueeText({key = scroll.key, text = title, x = x, y = y, width = width,
                height = height, size = font, color = color, bold = true,
                inkCentered = true, speed = 24 * scale, gap = 24 * scale})
        else
            local ink = {y = "center"}
            local top = y + height / 2
            draw.pushClip(x, y, width, height)
            draw.text(x, top, title, font, color, math.ceil(measured.width + 2 * scale),
                true, true, nil, nil, nil, ink)
            draw.popClip()
        end
        return
    end
    if model.dockTitle and model.dockTitle.title ~= title then model.dockTitle = nil end
    drawCenteredLabel(x + width / 2, y + height / 2, title, font, color, width, true)
end

local function drawHorizontalBarTitle(context, model, title, x, y, width, height, font, color)
    if context.surface == "dock" then
        drawDockTitle(context, model, title, x, y, width, height, font, color)
    else
        drawCenteredLabel(x + width / 2, y + height / 2, title, font, color, width, true)
    end
end

local function mediaBarMetrics(thickness, scale, vertical, title, count, statusBar)
    local padding, gap, usable = barInsets(thickness, scale)
    local horizontalDock = not vertical and not statusBar
    local endPadding = horizontalDock and math.min(padding, 3 * scale) or padding
    local twoRows = not vertical and thickness >= 48 * scale and title ~= nil and count > 0
    local singleStatusRow = statusBar and not twoRows
    local contentHeight = singleStatusRow and usable * 0.86 or usable
    local titleHeight = title and math.min((singleStatusRow and 16 or 18) * scale, contentHeight) or 0
    local titleFont = math.min((singleStatusRow and 12 or 13) * scale, titleHeight * 0.76)
    local titleWidth = 0
    if title then
        if vertical then titleWidth = usable
        elseif statusBar then titleWidth = textWidth(title, titleFont, true, 180 * scale, scale)
        else titleWidth = 84 * scale end
    end
    local cover = displays("showArtwork") and math.min((singleStatusRow and 29 or 36) * scale, contentHeight) or 0
    local button = math.min((vertical and 28 or singleStatusRow and 22 or 26) * scale,
        twoRows and math.max(1, usable - titleHeight - gap) or contentHeight)
    local controlLayout, skipButton
    local controlLength = controlsLength(count, button, gap)
    if vertical then
        controlLayout, controlLength, button, skipButton = verticalControls(usable, scale, button, gap, count)
    end
    local detailsGap = title and count > 0 and gap or 0
    local details
    if vertical then
        details = controlLength + titleHeight + detailsGap
    else
        details = twoRows and math.max(titleWidth, controlLength) or
            titleWidth + controlLength + detailsGap
    end
    local artworkGap = (vertical or horizontalDock) and gap or (2 * gap + scale)
    local length = cover + details + (cover > 0 and details > 0 and artworkGap or 0)
    return {
        padding = endPadding, gap = gap, artworkGap = artworkGap, cover = cover, titleFont = titleFont,
        titleHeight = titleHeight, titleWidth = titleWidth, button = button, twoRows = twoRows,
        controlLayout = controlLayout, skipButton = skipButton,
        length = math.max(length + 2 * endPadding, usable + 2 * padding),
    }
end

local function useCompactStatusBar(context, thickness)
    if context.surface ~= "statusBar" then return false end
    local scale = context.dpi.scaleX
    local _, _, usable = barInsets(thickness, scale)
    return usable < 24 * scale
end

local function compactStatusFont(thickness, scale)
    return math.min(11 * scale, thickness * 0.48)
end

function M.size(context, trackTitle)
    local size = context.pixelSize
    local vertical = context.orientation == "vertical"
    local thickness = vertical and size.width or size.height
    local scale = context.dpi.scaleX
    local statusBar = context.surface == "statusBar"
    local title = displays("showTitle") and (statusBar and trackTitle or "") or nil
    if useCompactStatusBar(context, thickness) then
        if not title then return 28 end
        local width = textWidth(title, compactStatusFont(thickness, scale), false, 180 * scale, scale)
        return 33 + width / scale
    end
    local count = (displays("showPrevious") and 1 or 0) +
        (displays("showPlayPause") and 1 or 0) +
        (displays("showNext") and 1 or 0)
    return mediaBarMetrics(thickness, scale, vertical, title, count, statusBar).length / scale
end

local function renderMediaBar(context, model, width, height, track, palette, glyphs)
    local vertical = context.orientation == "vertical"
    local scale = context.dpi.scaleX
    local title = displays("showTitle") and track.title or nil
    local buttons = barButtons(track, glyphs)
    local count = #buttons
    local statusBar = context.surface == "statusBar"
    local metrics = mediaBarMetrics(vertical and width or height, scale, vertical, title, count, statusBar)
    local padding, gap, cover, size = metrics.padding, metrics.gap, metrics.cover, metrics.button
    local titleHeight, titleFont = metrics.titleHeight, metrics.titleFont

    if not title then model.dockTitle = nil end
    if not title and count == 0 then
        if cover > 0 then
            disc(track, width/2, height/2, cover, palette, glyphs.music)
        else
            draw.glyph(glyphs.music, width / 2, height / 2,
                math.min(width, height) * 0.45, palette.primary, "fa")
        end
        return
    end

    local cursor = padding
    if cover > 0 then
        local x, y = cursor, (height - cover) / 2
        if vertical then x, y = (width - cover) / 2, cursor end
        disc(track, x+cover/2, y+cover/2, cover, palette, glyphs.music)
        cursor = cursor + cover + metrics.artworkGap
    end

    if vertical then
        if title then
            drawDockTitle(context, model, title, padding, cursor, metrics.titleWidth,
                titleHeight, titleFont, palette.primary)
            cursor = cursor + titleHeight + gap
        end
        if metrics.controlLayout == "split" then
            drawBarButton(buttons[2], (width - size) / 2, cursor, size, palette)
            local skipSize = metrics.skipButton
            local skipX = (width - controlsLength(2, skipSize, gap)) / 2
            local skipY = cursor + size + gap
            drawBarButton(buttons[1], skipX, skipY, skipSize, palette)
            drawBarButton(buttons[3], skipX + skipSize + gap, skipY, skipSize, palette)
        elseif metrics.controlLayout == "stack" then
            drawBarControls(buttons, (width - size) / 2, cursor, size, gap, true, palette)
        else
            local controlWidth = controlsLength(count, size, gap)
            drawBarControls(buttons, (width - controlWidth) / 2, cursor, size, gap, false, palette)
        end
        return
    end

    local available = math.max(0, width - cursor - padding)
    if count > 0 then
        gap = math.min(gap, available / (2 * count))
        size = math.min(size, (available - (count - 1) * gap) / count)
    end
    local controlsWidth = controlsLength(count, size, gap)
    local center = cursor + available / 2
    if metrics.twoRows then
        local top = (height - titleHeight - gap - size) / 2
        local titleWidth = statusBar and available or math.min(metrics.titleWidth, available)
        drawHorizontalBarTitle(context, model, title, center - titleWidth / 2, top,
            titleWidth, titleHeight, titleFont, palette.primary)
        drawBarControls(buttons, center - controlsWidth / 2,
            top + titleHeight + gap, size, gap, false, palette)
        return
    end
    local titleWidth = math.min(metrics.titleWidth,
        math.max(0, available - controlsWidth - (count > 0 and gap or 0)))
    local joinGap = titleWidth >= 1 and count > 0 and gap or 0
    local left = center - (titleWidth + joinGap + controlsWidth) / 2
    if title then
        drawHorizontalBarTitle(context, model, title, left, (height - titleHeight) / 2,
            titleWidth, titleHeight, titleFont, palette.primary)
    end
    drawBarControls(buttons, left + titleWidth + joinGap,
        (height - size) / 2, size, gap, false, palette)
end

function M.panel(track, palette, glyphs)
    local width, height = layout.width(), layout.height()
    local buttons = barButtons(track, glyphs)
    local showTitle = displays("showTitle")
    local inset = math.min(width * 0.05, height * 0.08)
    local contentX = inset
    registerBarInteraction(width, height, false, track)
    if displays("showArtwork") then
        local cover = math.min(width * 0.29, height - 2 * inset)
        local coverX = not showTitle and #buttons == 0 and (width - cover) / 2 or inset
        disc(track, coverX+cover/2, height/2, cover, palette, glyphs.music)
        contentX = contentX + cover + inset
    end

    local availableWidth = math.max(1, width - contentX - inset)
    local center = contentX + availableWidth / 2
    local font = math.min(19, height * 0.16)
    local subtitle = track.artist
    local lineHeight = font * 1.35
    local titleBlock = showTitle and (subtitle ~= "" and lineHeight * 2 or lineHeight) or 0
    local size = #buttons > 0 and math.min(34, height * 0.28, availableWidth / (#buttons * 1.25)) or 0
    local gap = titleBlock > 0 and size > 0 and inset or 0
    local y = (height - titleBlock - gap - size) / 2
    if showTitle then
        drawCenteredLabel(center, y + lineHeight / 2, track.title, font,
            palette.primary, availableWidth, true)
        if subtitle ~= "" then
            drawCenteredLabel(center, y + lineHeight * 1.5, subtitle, font * 0.76, palette.secondary,
                availableWidth, false)
        end
    end
    if titleBlock == 0 and size == 0 and contentX == inset then
        draw.glyph(glyphs.music, width / 2, height / 2,
            math.min(width, height) * 0.28, palette.primary, "fa")
    end
    local controlGap = size * 0.25
    local controlWidth = controlsLength(#buttons, size, controlGap)
    drawBarControls(buttons, center - controlWidth / 2, y + titleBlock + gap,
        size, controlGap, false, palette)
end

function M.render(context, model, track, palette, glyphs)
    local width, height = layout.width(), layout.height()
    local compact = useCompactStatusBar(context, height)
    registerBarInteraction(width, height, context.surface == "statusBar" and not compact,
        track)
    if not compact then
        renderMediaBar(context, model, width, height, track, palette, glyphs)
        return
    end
    local scale = context.dpi.scaleX
    local iconWidth = math.min(width, 28 * scale)
    draw.glyph(M.statusGlyph, iconWidth / 2, height / 2,
        math.min(15 * scale, height * 0.7), palette.primary, "fluent")
    if displays("showTitle") and width > iconWidth + 5 * scale then
        local available = width - iconWidth - 5 * scale
        drawCenteredLabel(iconWidth + available / 2, height / 2, track.title,
            compactStatusFont(height, scale), palette.primary, available, false)
    end
end

return M
