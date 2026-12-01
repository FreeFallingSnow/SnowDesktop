-- media-controls/main.lua - API v2 media session controls and app launcher
local mediaCurrent
local mediaArtwork
local launcherBinding
local hasBar = widget.hasFeature("widget.bar")

local fluent = {
    settings = utf8.char(0xF6A9),
    clear = utf8.char(0xF369), -- dismiss_20_regular
}

local fontAwesome = {
    music = utf8.char(0xF001),
}
local statusGlyph = utf8.char(0xE854)

local palettes = {
    dark = {
        title = 0xFFFFFF,
        subtitle = 0xF1F5F9,
        btnText = 0xFFFFFF,
        btnDisabled = 0x64748B,
        btnBg = 0xFFFFFF,
    },
    light = {
        title = 0x1E293B,
        subtitle = 0x334155,
        btnText = 0x1E293B,
        btnDisabled = 0x94A3B8,
        btnBg = 0x000000,
    },
}

local settings = {
    fields = {
        {
            key = "showArtwork",
            agentDescription = "Displays available artwork from the current media session. The compact and wide layouts reserve artwork space differently.",
            label = l10n.tr("lua_widget.media_control.show_artwork"),
            type = "bool",
            default = true,
        },
        {
            key = "launcherReference",
            agentDescription = "Binds the player that can be opened from the inactive media card. Set it through the application reference picker.",
            label = l10n.tr("lua_widget.media_control.select_launcher"),
            type = "appReference",
            binding = "idlePlayer",
            emptyLabel = l10n.tr("lua_widget.media_control.not_set"),
            noResultsLabel =
                l10n.tr("lua_widget.media_control.no_search_results"),
        },
    },
}

local barDisplaySettings = {
    {
        key = "showTitle",
        label = l10n.tr("lua_widget.media_control.show_title"),
        agentDescription = "Shows the media title in the Dock, status bar and status bar panel.",
    },
    {
        key = "showPrevious",
        label = l10n.tr("lua_widget.media_control.show_previous"),
        agentDescription = "Shows the previous-track button in the Dock and in the status bar panel.",
    },
    {
        key = "showPlayPause",
        label = l10n.tr("lua_widget.media_control.show_play_pause"),
        agentDescription = "Shows the play or pause button in the Dock and in the status bar panel.",
    },
    {
        key = "showNext",
        label = l10n.tr("lua_widget.media_control.show_next"),
        agentDescription = "Shows the next-track button in the Dock and in the status bar panel.",
    },
}
if hasBar then
    for _, field in ipairs(barDisplaySettings) do
        field.type = "bool"
        field.default = true
        settings.fields[#settings.fields + 1] = field
    end
end

local function displays(key)
    return storage.get(key) ~= "0"
end

local function getPalette()
    local theme = widget.theme()
    if theme and theme.contentTheme == 1 then
        return palettes.light
    end
    return palettes.dark
end

local function currentSession()
    if not mediaCurrent then return nil end
    local snapshot = mediaCurrent:value()
    if not snapshot.available or not snapshot.value then return nil end
    local session = snapshot.value.session
    if not session or session.playbackStatus == "closed" then return nil end
    return session
end

local function currentArtwork(session)
    if not session or not mediaArtwork or
        storage.get("showArtwork") == "0" then
        return nil
    end
    local snapshot = mediaArtwork:value()
    if not snapshot.available or not snapshot.value then return nil end
    local artwork = snapshot.value
    if artwork.sessionId ~= session.id or not artwork.image then return nil end
    return artwork
end

local function currentLauncher()
    if not launcherBinding then return nil end
    return launcherBinding:item()
end

local function chooseLauncher()
    if launcherBinding then
        launcherBinding:pick()
    else
        widget.openSettings()
    end
end

local function startMediaAction(model, taskName, pendingState)
    if not widget.hasPermission("media.action") then return end
    local session = currentSession()
    if not session then return end
    local taskId, err = task.start(taskName, {
        sessionId = session.id,
    })
    if taskId then
        model.mediaTasks[tostring(taskId)] = taskName
        model.pendingState = pendingState
    else
        model.pendingState = nil
        widget.log("warn", taskName .. " rejected: " .. tostring(err))
    end
end

local function startLauncher(model)
    local launcher = currentLauncher()
    if not launcher then
        chooseLauncher()
        return
    end
    if launcher.availability ~= "available" then
        widget.log("warn", "bound launcher is unavailable")
        return
    end
    if not widget.hasFeature("task.app.launch") or
        not widget.hasPermission("app.launch") then
        widget.openSettings()
        return
    end
    local taskId, err = task.start("app.launch", {
        ref = launcher.reference,
    })
    if taskId then
        model.launchTask = taskId
    else
        widget.log("warn", "app.launch rejected: " .. tostring(err))
    end
end

local function setup()
    launcherBinding = slots.binding("idlePlayer")
    mediaCurrent = data.subscribe("media.current", {
        maxAgeMs = 500,
        whenHidden = "throttle",
    })
    mediaArtwork = data.subscribe("media.artwork", {
        maxAgeMs = 500,
        whenHidden = "throttle",
    })

    return {
        pendingState = nil,
        mediaTasks = {},
        launchTask = nil,
    }
end

local function drawButton(model, id, taskName, glyph, label,
    x, y, size, enabled, palette, pendingState)
    local hovered = enabled and interaction.isHovered(id)
    local pressed = enabled and interaction.isPressed(id)
    local alpha = enabled and (pressed and 0.22 or (hovered and 0.16 or 0.10)) or 0.04
    local foreground = enabled and palette.btnText or palette.btnDisabled
    draw.rect(x, y, size, size, palette.btnBg, size * 0.22, alpha)
    draw.glyph(glyph, x + size / 2, y + size / 2, size * 0.76, foreground, "fa")
    if not enabled then return end

    interaction.region({
        key = id,
        shape = {
            type = "roundedRect",
            x = x,
            y = y,
            width = size,
            height = size,
            radius = size * 0.22,
        },
        cursor = "hand",
        events = {
            click = {
                id = taskName,
                value = { pendingState = pendingState or "" },
            },
        },
        accessibility = {
            role = "button",
            label = label,
        },
    })
end

local function drawArtworkPlaceholder(x, y, size, palette)
    local radius = size * 0.10
    draw.rect(x, y, size, size, palette.btnBg, radius, 0.07)
    draw.glyph(fontAwesome.music, x + size / 2, y + size / 2,
        size * 0.42, palette.btnDisabled, "fa")
    draw.strokeRect(x, y, size, size,
        palette.btnText, radius, size * 0.012, 0.14)
end

local function horizontalArtworkInset(width, height)
    return math.min(width * 0.025, height * 0.055)
end

local function playbackState(model, session)
    local playing = session ~= nil and session.playbackStatus == "playing"
    if model.pendingState == "playing" then
        if playing then model.pendingState = nil end
        return true
    elseif model.pendingState == "paused" then
        if not playing then model.pendingState = nil end
        return false
    end
    return playing
end

local function render(_context, model)
    local width = layout.width()
    local height = layout.height()
    local palette = getPalette()
    local session = currentSession()
    local available = session ~= nil
    local controls = available and session.controls or {}
    local canControl = widget.hasPermission("media.action")
    local showArtwork = storage.get("showArtwork") ~= "0"
    local artwork = showArtwork and currentArtwork(session) or nil
    local launcher = currentLauncher()

    local isPlaying = playbackState(model, session)

    local title = available and session.title ~= "" and session.title or
        l10n.tr("lua_widget.media_control.not_playing")
    local subtitle = ""
    if available then
        subtitle = session.artist ~= "" and session.artist or session.sourceName
    elseif launcher then
        subtitle = launcher.title
    else
        subtitle = l10n.tr("lua_widget.media_control.configure_launcher")
    end

    interaction.region({
        key = "media.surface",
        shape = {
            type = "rect",
            x = 0,
            y = 0,
            width = width,
            height = height,
        },
        events = {
            doubleClick = { id = "launcher.open" },
            contextMenu = { id = "media.menu", scope = "component" },
        },
        accessibility = {
            role = "group",
            label = l10n.tr("lua_widget.media_control.name"),
        },
    })

    if not available then
        local semanticMetrics = widget.hasFeature("ui.semanticMetrics.rowUnit") and
            ui.metrics() or nil
        local semanticScale = semanticMetrics and
            semanticMetrics.layoutRowHeight / 28 or nil
        local emptyTitleFont = semanticMetrics and
            14 * semanticScale or layout.fontCu(14)
        local emptyHintFont = semanticMetrics and
            10 * semanticScale or layout.fontCu(10)
        local emptyGap = semanticMetrics and
            4 * semanticScale or layout.cu(4)
        local titleMetrics = draw.measureText(
            title, emptyTitleFont, 0, true)
        local subtitleMetrics = draw.measureText(
            subtitle, emptyHintFont, 0, false)
        local blockHeight = titleMetrics.height + emptyGap +
            subtitleMetrics.height
        local textX = 0
        local textWidth = width
        local blockTop = math.max(0, (height - blockHeight) / 2)

        if showArtwork then
            local vertical = height > width * 1.05
            local padding = math.min(width * 0.045, height * 0.075)
            local contentWidth = width - padding * 2
            local contentHeight = height - padding * 2
            local artworkSize
            local contentGap = math.min(width * 0.035, height * 0.08)
            local artworkX
            local artworkY

            if vertical then
                artworkSize = math.min(contentWidth * 0.62,
                    contentHeight * 0.45)
                local groupHeight = artworkSize + contentGap + blockHeight
                local groupY = math.max(0, (height - groupHeight) * 0.5)
                artworkX = (width - artworkSize) * 0.5
                artworkY = groupY
                textX = padding
                textWidth = contentWidth
                blockTop = groupY + artworkSize + contentGap
            else
                artworkSize = math.min(contentHeight * 0.72,
                    contentWidth * 0.38)
                local artworkInset = horizontalArtworkInset(width, height)
                artworkX = padding + artworkInset
                artworkY = (height - artworkSize) * 0.5
                textX = artworkX + artworkSize + contentGap
                textWidth = math.max(1,
                    contentWidth - artworkInset - artworkSize - contentGap)
            end

            drawArtworkPlaceholder(artworkX, artworkY,
                artworkSize, palette)
        end

        local titleWidth = math.min(textWidth, titleMetrics.width)
        local subtitleWidth = math.min(textWidth, subtitleMetrics.width)
        draw.text(textX + math.max(0, (textWidth - titleWidth) / 2), blockTop,
            title, emptyTitleFont, palette.title,
            math.min(textWidth, math.max(1, titleWidth + 1)),
            true, true, 0, 0.78)
        draw.text(textX + math.max(0, (textWidth - subtitleWidth) / 2),
            blockTop + titleMetrics.height + emptyGap,
            subtitle, emptyHintFont, palette.subtitle,
            math.min(textWidth, math.max(1, subtitleWidth + 1)),
            false, true, 0, 0.62)
        return
    end

    local vertical = height > width * 1.05
    local padding = math.min(width * 0.045, height * 0.075)
    local contentWidth = width - padding * 2
    local contentHeight = height - padding * 2
    local artworkSize = 0
    local contentGap = 0
    if showArtwork then
        if vertical then
            artworkSize = math.min(contentWidth * 0.62,
                contentHeight * 0.45)
        else
            artworkSize = math.min(contentHeight * 0.72,
                contentWidth * 0.38)
        end
        contentGap = math.min(width * 0.035, height * 0.08)
    end

    local artworkInset = showArtwork and not vertical and
        horizontalArtworkInset(width, height) or 0
    local detailsWidth = vertical and contentWidth or
        contentWidth - artworkInset - artworkSize - contentGap
    local buttonSize
    local titleFont
    if vertical then
        buttonSize = math.min(contentWidth * 0.16,
            contentHeight * 0.14)
        titleFont = math.min(contentWidth * 0.075,
            contentHeight * 0.06)
    else
        buttonSize = math.min(contentHeight * 0.30,
            detailsWidth * 0.18)
        titleFont = math.min(contentHeight * 0.15,
            detailsWidth * 0.09)
    end
    local subtitleFont = titleFont * 0.76
    local buttonGap = buttonSize * 0.30
    local buttonTotal = buttonSize * 3 + buttonGap * 2
    local titleHeight = titleFont * 1.45
    local subtitleHeight = subtitle ~= "" and subtitleFont * 1.45 or 0
    local textGap = subtitle ~= "" and titleFont * 0.16 or 0
    local controlGap = titleFont * 0.38
    local detailsHeight = titleHeight + subtitleHeight + textGap +
        controlGap + buttonSize

    local artworkX
    local artworkY
    local textX
    local detailsY
    if vertical then
        local groupHeight = artworkSize + contentGap + detailsHeight
        local groupY = (height - groupHeight) * 0.5
        artworkX = (width - artworkSize) * 0.5
        artworkY = groupY
        textX = padding
        detailsY = groupY + artworkSize + contentGap
    else
        artworkX = padding + artworkInset
        artworkY = (height - artworkSize) * 0.5
        textX = artworkX + artworkSize + contentGap
        detailsY = (height - detailsHeight) * 0.5
    end

    if artworkSize > 0 then
        if artwork then
            if widget.hasFeature("draw.imageFit.roundedClip") then
                draw.imageFit(artwork.image, artworkX, artworkY,
                    artworkSize, artworkSize, "cover", "center",
                    1.0, "linear", 0, 0.5, 0.5, artworkSize * 0.10)
            else
                draw.imageFit(artwork.image, artworkX, artworkY,
                    artworkSize, artworkSize, "cover", "center",
                    1.0, "linear")
            end
            draw.strokeRect(artworkX, artworkY, artworkSize, artworkSize,
                palette.btnText, artworkSize * 0.10,
                artworkSize * 0.012, 0.16)
        else
            drawArtworkPlaceholder(artworkX, artworkY,
                artworkSize, palette)
        end
    end

    local function drawLabel(text, y, font, color, bold)
        local x = textX
        if vertical then
            local metrics = draw.measureText(text, font, detailsWidth, bold)
            x = textX + (detailsWidth - metrics.width) * 0.5
        end
        draw.text(x, y, text, font, color, detailsWidth, bold, true)
    end

    drawLabel(title, detailsY, titleFont, palette.title, true)
    if subtitle ~= "" then
        drawLabel(subtitle, detailsY + titleHeight + textGap,
            subtitleFont, palette.subtitle, false)
    end

    local buttonY = detailsY + titleHeight + subtitleHeight + textGap +
        controlGap
    local buttonX = textX + (detailsWidth - buttonTotal) * 0.5

    drawButton(model, "media.previous", "media.previous", "",
        l10n.tr("lua_widget.media_control.previous"),
        buttonX, buttonY, buttonSize,
        available and canControl and controls.canPrevious,
        palette)
    drawButton(model, "media.toggle", "media.toggle",
        isPlaying and "" or "",
        l10n.tr(isPlaying and "lua_widget.media_control.pause" or
            "lua_widget.media_control.play"),
        buttonX + buttonSize + buttonGap, buttonY, buttonSize,
        available and canControl and controls.canPlayPause,
        palette, isPlaying and "paused" or "playing")
    drawButton(model, "media.next", "media.next", "",
        l10n.tr("lua_widget.media_control.next"),
        buttonX + (buttonSize + buttonGap) * 2, buttonY, buttonSize,
        available and canControl and controls.canNext,
        palette)
end

local function barButtons(model, session)
    local playing = playbackState(model, session)
    local controls = session and session.controls or {}
    local permitted = widget.hasPermission("media.action")
    local buttons = {}
    if displays("showPrevious") then
        buttons[#buttons + 1] = {
            id = "media.previous", glyph = utf8.char(0xF048),
            label = l10n.tr("lua_widget.media_control.previous"),
            enabled = permitted and controls.canPrevious,
        }
    end
    if displays("showPlayPause") then
        buttons[#buttons + 1] = {
            id = "media.toggle", glyph = utf8.char(playing and 0xF04C or 0xF04B),
            label = playing and l10n.tr("lua_widget.media_control.pause") or
                l10n.tr("lua_widget.media_control.play"),
            enabled = permitted and controls.canPlayPause,
            pendingState = playing and "paused" or "playing",
        }
    end
    if displays("showNext") then
        buttons[#buttons + 1] = {
            id = "media.next", glyph = utf8.char(0xF051),
            label = l10n.tr("lua_widget.media_control.next"),
            enabled = permitted and controls.canNext,
        }
    end
    return buttons
end

local function registerBarMenu(width, height)
    interaction.region({
        key = "media.bar",
        shape = { type = "rect", x = 0, y = 0, width = width, height = height },
        events = { contextMenu = { id = "media.menu", scope = "component" } },
        accessibility = { role = "group", label = l10n.tr("lua_widget.media_control.name") },
    })
end

local function drawBarArtwork(session, x, y, size, palette)
    local artwork = currentArtwork(session)
    if not artwork then
        drawArtworkPlaceholder(x, y, size, palette)
        return
    end
    if widget.hasFeature("draw.imageFit.roundedClip") then
        draw.imageFit(artwork.image, x, y, size, size, "cover", "center",
            1.0, "linear", 0, 0.5, 0.5, size * 0.10)
    else
        draw.imageFit(artwork.image, x, y, size, size, "cover", "center",
            1.0, "linear")
    end
end

local function mediaTitle(session)
    return session and session.title ~= "" and session.title or
        l10n.tr("lua_widget.media_control.not_playing")
end

local function dockMetrics(thickness, vertical, count)
    local padding = math.min(math.max(1, thickness * 0.12), 7)
    local gap = math.min(math.max(1, thickness * 0.08), 5)
    local usable = math.max(1, thickness - 2 * padding)
    local hasArtwork = displays("showArtwork")
    local hasTitle = displays("showTitle")
    local twoRows = not vertical and thickness >= 48 and hasTitle and count > 0
    local titleHeight = math.min(18, usable)
    local titleWidth = hasTitle and math.min(170, math.max(98, thickness * 2.5)) or 0
    local cover = hasArtwork and math.min(36, usable) or 0
    local button = math.min(vertical and 28 or 26,
        twoRows and math.max(1, usable - titleHeight - gap) or usable)
    local controlLength = count > 0 and (count * button + (count - 1) * gap) or 0
    local details, length
    if vertical then
        details = controlLength + (hasTitle and titleHeight or 0) +
            (hasTitle and count > 0 and gap or 0)
    else
        details = twoRows and math.max(titleWidth, controlLength) or
            titleWidth + controlLength + (hasTitle and count > 0 and gap or 0)
    end
    length = cover + details + (cover > 0 and details > 0 and gap or 0)
    return {
        padding = padding, gap = gap, cover = cover, title = hasTitle,
        titleHeight = titleHeight, titleWidth = titleWidth, button = button,
        controlLength = controlLength, twoRows = twoRows,
        length = math.max(length, usable) + 2 * padding,
    }
end

local function measureDock(context, _model)
    local size = context.logicalSize
    local vertical = context.orientation == "vertical"
    local count = (displays("showPrevious") and 1 or 0) +
        (displays("showPlayPause") and 1 or 0) +
        (displays("showNext") and 1 or 0)
    return dockMetrics(vertical and size.width or size.height, vertical, count).length
end

local function renderDock(context, model)
    local width, height = layout.width(), layout.height()
    local vertical = context.orientation == "vertical"
    local scale = math.max(0.01, context.dpi.scaleX)
    local palette = getPalette()
    local session = currentSession()
    local buttons = barButtons(model, session)
    local metrics = dockMetrics((vertical and width or height) / scale, vertical, #buttons)
    local padding, gap = metrics.padding * scale, metrics.gap * scale
    local cover, size = metrics.cover * scale, metrics.button * scale
    local titleHeight = metrics.titleHeight * scale
    local titleWidth = metrics.titleWidth * scale

    registerBarMenu(width, height)
    if cover == 0 and not metrics.title and #buttons == 0 then
        draw.glyph(fontAwesome.music, width / 2, height / 2,
            math.min(width, height) * 0.45, palette.title, "fa")
        return
    end

    local cursor = padding
    if cover > 0 then
        local x, y = cursor, (height - cover) / 2
        if vertical then x, y = (width - cover) / 2, cursor end
        drawBarArtwork(session, x, y, cover, palette)
        cursor = cursor + cover + gap
    end

    local controlX, controlY = cursor, (height - size) / 2
    if metrics.title then
        local x, y = cursor, (height - titleHeight) / 2
        if vertical then
            x, y, titleWidth = padding, cursor, math.max(1, width - padding * 2)
            controlY = cursor + titleHeight + gap
        elseif metrics.twoRows then
            y = (height - titleHeight - size - gap) / 2
            controlY = y + titleHeight + gap
        else
            controlX = cursor + titleWidth + gap
        end
        draw.text(x, y, mediaTitle(session), math.min(13 * scale, titleHeight * 0.76),
            palette.title, titleWidth, true, true)
    elseif vertical then
        controlY = cursor
    end
    if vertical then controlX = (width - size) / 2 end
    for index, button in ipairs(buttons) do
        local offset = (index - 1) * (size + gap)
        drawButton(model, button.id, button.id, button.glyph, button.label,
            controlX + (vertical and 0 or offset), controlY + (vertical and offset or 0),
            size, button.enabled, palette, button.pendingState)
    end
end

local function renderStatusPanel(_context, model)
    local width, height = layout.width(), layout.height()
    local session = currentSession()
    local palette = getPalette()
    local buttons = barButtons(model, session)
    local inset = math.min(width * 0.05, height * 0.08)
    local contentX = inset
    registerBarMenu(width, height)
    if displays("showArtwork") then
        local cover = math.min(width * 0.29, height - 2 * inset)
        drawBarArtwork(session, inset, (height - cover) / 2, cover, palette)
        contentX = contentX + cover + inset
    end

    local availableWidth = math.max(1, width - contentX - inset)
    local showTitle = displays("showTitle")
    local font = math.min(19, height * 0.16)
    local subtitle = session and (session.artist ~= "" and session.artist or session.sourceName) or ""
    local lineHeight = font * 1.35
    local titleBlock = showTitle and (subtitle ~= "" and lineHeight * 2 or lineHeight) or 0
    local size = #buttons > 0 and math.min(34, height * 0.28, availableWidth / (#buttons * 1.25)) or 0
    local gap = titleBlock > 0 and size > 0 and inset or 0
    local y = (height - titleBlock - gap - size) / 2
    if showTitle then
        draw.text(contentX, y, mediaTitle(session), font, palette.title, availableWidth, true, true)
        if subtitle ~= "" then
            draw.text(contentX, y + lineHeight, subtitle, font * 0.76, palette.subtitle,
                availableWidth, false, true)
        end
    end
    if titleBlock == 0 and size == 0 and contentX == inset then
        draw.glyph(fontAwesome.music, width / 2, height / 2,
            math.min(width, height) * 0.28, palette.title, "fa")
    end
    local controlY = y + titleBlock + gap
    for index, button in ipairs(buttons) do
        drawButton(model, button.id, button.id, button.glyph, button.label,
            contentX + (index - 1) * size * 1.25, controlY,
            size, button.enabled, palette, button.pendingState)
    end
end

local function measureStatusBar(_context, _model)
    return displays("showTitle") and 142 or 28
end

local function renderStatusBar(context, _model)
    local width, height = layout.width(), layout.height()
    local scale = context.dpi.scaleX
    local palette = getPalette()
    local iconWidth = math.min(width, 28 * scale)
    draw.glyph(statusGlyph, iconWidth / 2, height / 2,
        math.min(15 * scale, height * 0.7), palette.title, "fluent")
    if displays("showTitle") and width > iconWidth + 5 * scale then
        local font = math.min(11 * scale, height * 0.48)
        draw.text(iconWidth, (height - font * 1.35) / 2, mediaTitle(currentSession()),
            font, palette.title, width - iconWidth - 5 * scale, false, true)
    end
    registerBarMenu(width, height)
end

local function event(_context, model, value)
    if value.kind == "task.complete" then
        if value.taskId == model.launchTask then
            model.launchTask = nil
            if not value.ok then
                widget.log("warn", "app.launch failed: " ..
                    tostring(value.error))
            end
            return
        end
        local mediaTask = model.mediaTasks[tostring(value.taskId)]
        if mediaTask then
            model.mediaTasks[tostring(value.taskId)] = nil
            if not value.ok then
                model.pendingState = nil
                widget.log("warn", mediaTask .. " failed: " ..
                    tostring(value.error))
            end
        end
        return
    end

    if value.kind ~= "action" then return end
    if hasBar then
        if value.id == "display.showArtwork" then
            storage.set("showArtwork", displays("showArtwork") and "0" or "1")
            widget.invalidate()
            return
        end
        for _, field in ipairs(barDisplaySettings) do
            if value.id == "display." .. field.key then
                storage.set(field.key, displays(field.key) and "0" or "1")
                widget.invalidate()
                return
            end
        end
    end
    if value.id == "media.previous" then
        startMediaAction(model, "media.previous")
    elseif value.id == "media.toggle" then
        local pendingState = value.value and value.value.pendingState or nil
        startMediaAction(model, "media.toggle", pendingState)
    elseif value.id == "media.next" then
        startMediaAction(model, "media.next")
    elseif value.id == "launcher.open" then
        if not currentSession() then startLauncher(model) end
    elseif value.id == "launcher.configure" then
        chooseLauncher()
    elseif value.id == "launcher.clear" then
        if currentLauncher() then launcherBinding:clear() end
    end
end

local function menu(_context, _model, request)
    if request.id ~= "media.menu" then return nil end
    local launcher = currentLauncher()
    local items = {
        {
            id = "launcher.configure",
            label = l10n.tr("lua_widget.media_control.configure_launcher") .. "\t" ..
                (launcher and launcher.title or l10n.tr("lua_widget.media_control.not_set")),
            icon = fluent.settings,
            iconFont = "fluent",
        },
    }
    if launcher then
        items[#items + 1] = { type = "separator" }
        items[#items + 1] = {
            id = "launcher.clear",
            label = l10n.tr("lua_widget.media_control.clear_launcher"),
            icon = fluent.clear,
            iconFont = "fluent",
        }
    end
    if hasBar then
        local options = {
            {
                id = "display.showArtwork",
                label = l10n.tr("lua_widget.media_control.show_artwork"),
                checked = displays("showArtwork"),
            },
        }
        for _, field in ipairs(barDisplaySettings) do
            options[#options + 1] = {
                id = "display." .. field.key,
                label = field.label,
                checked = displays(field.key),
            }
        end
        items[#items + 1] = {
            label = l10n.tr("lua_widget.media_control.display"),
            children = options,
        }
    end
    return ui.menu(items)
end

local function migrateStorage(oldVersion, newVersion)
    if oldVersion >= 3 or newVersion < 3 then return end
    storage.remove("launcher")
    storage.remove("launcherSearch")
    storage.remove("launcherTitle")
end

return widget.define({
    name = l10n.tr("lua_widget.media_control.name"),
    useCustomStyle = true,
    followPersonalizationDefault = true,
    bottomBarHover = true,
    bg = 0x0F172A,
    border = 0xFFFFFF,
    alpha = 0.42,
    borderAlpha = 0.16,
    gradientEndA = 0.30,
    settings = settings,
    setup = setup,
    render = render,
    statusBar = hasBar and {
        mode = "placement",
        glyph = statusGlyph,
        size = measureStatusBar,
        render = renderStatusBar,
        panelWidth = 370,
        panelHeight = 170,
        panel = renderStatusPanel,
    } or nil,
    dock = hasBar and { size = measureDock, render = renderDock } or nil,
    event = event,
    menu = menu,
    migrateStorage = migrateStorage,
})
