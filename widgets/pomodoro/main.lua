local sound = resource.audio("sound")

-- pomodoro/main.lua - API v2 Pomodoro timer with background deadlines
local DEFAULT_WORK_COLOR = 0xFF6347
local DEFAULT_BREAK_COLOR = 0x4ECDC4
local PANEL_WIDTH = 380
local PANEL_HEIGHT = 280
local hasBar = widget.hasFeature("widget.bar")
local hasBarDrawing = hasBar and widget.hasFeature("draw.glyph") and
    widget.hasFeature("draw.text.inkAlignment")
local hasDockPanel = hasBarDrawing and widget.hasFeature("widget.panel") and
    widget.hasFeature("view.surface.panel")

local fluent = {
    speaker = utf8.char(0xEB42), -- speaker_2_20_regular
    play = utf8.char(0xF605),
    pause = utf8.char(0xF5A1),
    stop = utf8.char(0xF72A),
    next = utf8.char(0xF569),
    reset = utf8.char(0xF19F),
    timer = utf8.char(0xED88),
    coffee = utf8.char(0xF3C4),
}

local descriptor

local settings = {
    fields = {
        { key = "soundEnabled",
            agentDescription = "Plays the component's alert sound at a phase transition. Enabling it requests audio playback access when needed.",
            label = l10n.tr("lua_widget.pomodoro.sound"), type = "bool", default = false,
            permissionOnEnable = "audio.playback",
        },
        { key = "workMin",
            agentDescription = "Sets the target duration of a work phase in minutes.",
            label = l10n.tr("lua_widget.pomodoro.work_minutes"), type = "duration", unit = "minutes", default = 25, min = 1, max = 120
        },
        { key = "breakMin",
            agentDescription = "Sets the short break duration in minutes. Long breaks use longBreakMin.",
            label = l10n.tr("lua_widget.pomodoro.short_break_minutes"), type = "duration", unit = "minutes", default = 5, min = 1, max = 60
        },
        { key = "longBreakMin",
            agentDescription = "Sets the duration in minutes of scheduled long breaks.",
            label = l10n.tr("lua_widget.pomodoro.long_break_minutes"), type = "duration", unit = "minutes", default = 15, min = 1, max = 120
        },
        { key = "longBreakInterval",
            agentDescription = "Selects how many completed work sessions trigger a long break.",
            label = l10n.tr("lua_widget.pomodoro.long_break_interval"), type = "int", default = 4, min = 1, max = 10
        },
        { key = "workColor",
            agentDescription = "Sets the work phase accent used by the timer view.",
            label = l10n.tr("lua_widget.pomodoro.work_color"), type = "color", default = DEFAULT_WORK_COLOR
        },
        { key = "breakColor",
            agentDescription = "Sets the break phase accent used by the timer view.",
            label = l10n.tr("lua_widget.pomodoro.break_color"), type = "color", default = DEFAULT_BREAK_COLOR
        },
    },
}

local function soundEnabled()
    local value = storage.get("soundEnabled")
    return value == true or value == 1 or value == "1" or value == "true"
end

local function playSound()
    if soundEnabled() and widget.hasFeature("task.audio.playback") and widget.hasPermission("audio.playback") then
        local id, err = task.start("audio.play", { source = sound, volume = 0.65 })
        if not id then widget.log("warn", "audio.play: " .. tostring(err)) end
    end
end

local function clampInteger(value, minimum, maximum, fallback)
    local number = math.floor(tonumber(value) or fallback)
    return math.max(minimum, math.min(maximum, number))
end

local function loadConfig()
    return {
        workMin = clampInteger(storage.get("workMin"), 1, 120, 25),
        breakMin = clampInteger(storage.get("breakMin"), 1, 60, 5),
        longBreakMin = clampInteger(storage.get("longBreakMin"), 1, 120, 15),
        longBreakInterval = clampInteger(storage.get("longBreakInterval"), 1, 10, 4),
        workColor = tonumber(storage.get("workColor")) or DEFAULT_WORK_COLOR,
        breakColor = tonumber(storage.get("breakColor")) or DEFAULT_BREAK_COLOR,
    }
end

local function configSignature(config)
    return table.concat({
        config.workMin,
        config.breakMin,
        config.longBreakMin,
        config.longBreakInterval,
    }, ":")
end

local function loadStyle()
    descriptor.bg = tonumber(storage.get("bg")) or
        tonumber(storage.get("bgColor")) or 0x151A21
    descriptor.border = tonumber(storage.get("border")) or
        tonumber(storage.get("borderColor")) or 0xFFFFFF
    descriptor.alpha = tonumber(storage.get("alpha")) or 0.42
    descriptor.gradientEndA = tonumber(storage.get("gradientEndA")) or 0.30
    if storage.get("followPersonalization") == "1" then
        local theme = widget.theme()
        if theme and theme.bg then
            descriptor.bg = theme.bg
            descriptor.border = theme.border or descriptor.border
            descriptor.alpha = theme.alpha or descriptor.alpha
            descriptor.gradientEndA = theme.gradientEndA or
                descriptor.gradientEndA
        end
    end
end

local function getPalette()
    local theme = widget.theme()
    local darkForeground = theme and theme.contentTheme == 1
    if darkForeground then
        return {
            text = "textPrimary",
            muted = "textSecondary",
            track = 0xDCE3EC,
            statusSurface = 0xEEF2F6,
            button = 0xE3E9F1,
        }
    end
    return {
        text = "textPrimary",
        muted = "textSecondary",
        track = 0x2A3648,
        statusSurface = 0x222D3D,
        button = 0x273449,
    }
end

local function nowSeconds()
    return math.floor(time.now() / 1000)
end

local function getState()
    local value = storage.get("state") or "idle"
    if value == "work" or value == "break" or value == "paused" then
        return value
    end
    return "idle"
end

local function getSessions()
    return math.max(0, math.floor(tonumber(storage.get("sessions")) or 0))
end

local function getPausedRemaining()
    return math.max(0,
        math.floor(tonumber(storage.get("pausedRemaining")) or 0))
end

local function targetForState(state, config)
    if state == "work" then return config.workMin * 60 end
    if state == "break" then
        local sessions = getSessions()
        if sessions > 0 and sessions % config.longBreakInterval == 0 then
            return config.longBreakMin * 60
        end
        return config.breakMin * 60
    end
    return config.workMin * 60
end

local function remainingSeconds(config, epochSeconds)
    local state = getState()
    if state == "idle" then return config.workMin * 60 end
    if state == "paused" then return getPausedRemaining() end
    local started = tonumber(storage.get("startedAtEpoch")) or epochSeconds
    local elapsed = math.max(0, epochSeconds - started)
    return math.max(0, targetForState(state, config) - elapsed)
end

local function progress(config, remaining)
    local state = getState()
    if state == "idle" then return 0 end
    local phase = state
    if state == "paused" then
        phase = storage.get("prevState") or "work"
        if phase ~= "work" and phase ~= "break" then phase = "work" end
    end
    local target = targetForState(phase, config)
    if target <= 0 then return 0 end
    return math.max(0, math.min(1, 1 - remaining / target))
end

local function updateTitle()
    local state = getState()
    if state == "work" then
        widget.setTitle(l10n.tr("lua_widget.pomodoro.title_work"))
    elseif state == "break" then
        widget.setTitle(l10n.tr("lua_widget.pomodoro.title_break"))
    elseif state == "paused" then
        widget.setTitle(l10n.tr("lua_widget.pomodoro.title_paused"))
    else
        widget.setTitle(l10n.tr("lua_widget.pomodoro.name"))
    end
end

local function postNotification(model, messageKey)
    playSound()
    if not widget.hasFeature("task.start") or
        not widget.hasFeature("task.notification.show") or
        not widget.hasPermission("notification.post") then
        return
    end
    local taskId, err = task.start("notification.show", {
        title = l10n.tr("lua_widget.pomodoro.name"),
        message = l10n.tr(messageKey),
    })
    if taskId then
        model.notificationTasks[tostring(taskId)] = true
    else
        widget.log("warn", "notification.show rejected: " .. tostring(err))
    end
end

local function configureSchedules(model, config)
    schedule.cancel("visual")
    schedule.cancel("deadline")
    local state = getState()
    if state ~= "work" and state ~= "break" then return end

    schedule.every("visual", 1000, { whenHidden = "pause" })
    local remaining = remainingSeconds(config, nowSeconds())
    schedule.after("deadline", math.max(1, remaining * 1000), {
        whenHidden = "continue",
    })
    model.configSignature = configSignature(config)
end

local function completePhase(model, config, notify)
    local state = getState()
    if state == "work" then
        storage.set("sessions", tostring(getSessions() + 1))
        storage.set("state", "break")
        storage.set("startedAtEpoch", tostring(nowSeconds()))
        storage.set("pausedRemaining", "0")
        storage.set("prevState", "")
        if notify then
            postNotification(model, "lua_widget.pomodoro.work_complete")
        end
    elseif state == "break" then
        if getSessions() >= config.longBreakInterval then
            storage.set("sessions", "0")
        end
        storage.set("state", "idle")
        storage.set("startedAtEpoch", "0")
        storage.set("pausedRemaining", "0")
        storage.set("prevState", "")
        if notify then
            postNotification(model, "lua_widget.pomodoro.break_complete")
        end
    else
        return false
    end
    updateTitle()
    configureSchedules(model, config)
    return true
end

local function reconcile(model, notify, deadlineExpired)
    local config = loadConfig()
    local signature = configSignature(config)
    local changed = signature ~= model.configSignature
    model.configSignature = signature
    local state = getState()
    if (state == "work" or state == "break") and
        remainingSeconds(config, nowSeconds()) <= 0 then
        completePhase(model, config, notify)
    elseif changed or deadlineExpired then
        configureSchedules(model, config)
    end
end

local function startWork(model)
    local config = loadConfig()
    storage.set("state", "work")
    storage.set("startedAtEpoch", tostring(nowSeconds()))
    storage.set("pausedRemaining", "0")
    storage.set("prevState", "")
    updateTitle()
    configureSchedules(model, config)
end

local function pauseTimer(model)
    local state = getState()
    if state ~= "work" and state ~= "break" then return end
    local config = loadConfig()
    storage.set("prevState", state)
    storage.set("pausedRemaining",
        tostring(remainingSeconds(config, nowSeconds())))
    storage.set("state", "paused")
    storage.set("startedAtEpoch", "0")
    updateTitle()
    configureSchedules(model, config)
end

local function resumeTimer(model)
    if getState() ~= "paused" then return end
    local config = loadConfig()
    local previous = storage.get("prevState") or "work"
    if previous ~= "work" and previous ~= "break" then previous = "work" end
    local target = targetForState(previous, config)
    local remaining = math.min(target, getPausedRemaining())
    storage.set("state", previous)
    storage.set("startedAtEpoch",
        tostring(nowSeconds() - (target - remaining)))
    storage.set("pausedRemaining", "0")
    storage.set("prevState", "")
    updateTitle()
    configureSchedules(model, config)
end

local function stopTimer(model)
    storage.set("state", "idle")
    storage.set("startedAtEpoch", "0")
    storage.set("pausedRemaining", "0")
    storage.set("prevState", "")
    updateTitle()
    configureSchedules(model, loadConfig())
end

local function skipPhase(model)
    local config = loadConfig()
    local state = getState()
    if state == "work" then
        storage.set("sessions", tostring(getSessions() + 1))
        storage.set("state", "break")
        storage.set("startedAtEpoch", tostring(nowSeconds()))
        postNotification(model, "lua_widget.pomodoro.work_skipped")
    elseif state == "break" then
        if getSessions() >= config.longBreakInterval then
            storage.set("sessions", "0")
        end
        storage.set("state", "work")
        storage.set("startedAtEpoch", tostring(nowSeconds()))
        postNotification(model, "lua_widget.pomodoro.break_skipped")
    else
        return
    end
    storage.set("pausedRemaining", "0")
    storage.set("prevState", "")
    updateTitle()
    configureSchedules(model, config)
end

local function resetTimer(model)
    storage.set("state", "idle")
    storage.set("startedAtEpoch", "0")
    storage.set("pausedRemaining", "0")
    storage.set("sessions", "0")
    storage.set("prevState", "")
    updateTitle()
    configureSchedules(model, loadConfig())
end

local function dispatchAction(model, action)
    if action == "pomodoro.start" then startWork(model)
    elseif action == "pomodoro.resume" then resumeTimer(model)
    elseif action == "pomodoro.pause" then pauseTimer(model)
    elseif action == "pomodoro.stop" then stopTimer(model)
    elseif action == "pomodoro.skip" then skipPhase(model)
    elseif action == "pomodoro.reset" then resetTimer(model)
    end
end

local function setup()
    local model = {
        configSignature = "",
        notificationTasks = {},
    }
    local state = getState()
    if (state == "work" or state == "break") and
        (tonumber(storage.get("startedAtEpoch")) or 0) <= 0 then
        storage.set("startedAtEpoch", tostring(nowSeconds()))
    end
    updateTitle()
    reconcile(model, false)
    return model
end

local function formatTime(seconds)
    local minutes = math.floor(seconds / 60)
    return string.format("%02d:%02d", minutes, math.floor(seconds % 60))
end

local function stateLabel(state)
    if state == "work" then
        return l10n.tr("lua_widget.pomodoro.state_work")
    elseif state == "break" then
        return l10n.tr("lua_widget.pomodoro.state_break")
    elseif state == "paused" then
        return l10n.tr("lua_widget.pomodoro.state_paused")
    end
    return l10n.tr("lua_widget.pomodoro.state_idle")
end

local function primaryAction(state)
    if state == "idle" then
        return "pomodoro.start", l10n.tr("lua_widget.pomodoro.start"), fluent.play
    elseif state == "paused" then
        return "pomodoro.resume", l10n.tr("lua_widget.pomodoro.resume"), fluent.play
    end
    return "pomodoro.pause", l10n.tr("lua_widget.pomodoro.pause"), fluent.pause
end

local function barSize(context)
    local thickness = context.logicalSize.height
    if context.orientation == "vertical" then
        return math.max(thickness, 32)
    end
    return math.max(thickness, 56 + math.min(thickness, 48) * 0.5)
end

local function renderBar(context)
    local width, height = layout.width(), layout.height()
    local vertical = context.orientation == "vertical"
    local thickness = vertical and width or height
    local scale = context.dpi.scaleX
    local state = getState()
    local dock = context.surface == "dock"
    local timeText = formatTime(remainingSeconds(loadConfig(), nowSeconds()))
    local color = widget.theme().contentTheme == 1 and 0x202020 or 0xFFFFFF
    local icon = state == "paused" and fluent.pause or
        (state == "break" and fluent.coffee or fluent.timer)
    local action, actionLabel, actionIcon = primaryAction(state)
    if dock then icon = actionIcon end

    local iconSize = math.min(16 * scale, thickness * (vertical and 0.40 or 0.58))
    local font = math.min(13 * scale, thickness * (vertical and 0.37 or 0.54))
    local inset = math.min(6 * scale, width * 0.12)
    local left = vertical and inset or inset * 2 + iconSize
    local textWidth = math.max(1, width - left - inset)
    local measured = draw.measureText(timeText, font, 0, true).width
    font = font * math.min(1, textWidth / math.max(1, measured + scale))
    draw.glyph(icon, vertical and width / 2 or inset + iconSize / 2,
        vertical and height * 0.29 or height / 2, iconSize, color, "fluent")
    draw.text(left + textWidth / 2, vertical and height * 0.73 or height / 2,
        timeText, font, color, textWidth, true, true, nil, nil, nil,
        { x = "center", y = "center" })

    local hasTooltip = widget.hasFeature("interaction.tooltip")
    local stateText = stateLabel(state) .. " · " .. timeText
    local function registerRegion(key, x, y, w, h, click, label, tooltip)
        interaction.region({
            key = key,
            shape = { type = "rect", x = x, y = y, width = w, height = h },
            cursor = "hand",
            events = {
                click = click and { id = click } or nil,
                contextMenu = { id = "pomodoro.menu", scope = "component" },
            },
            accessibility = label and { role = "button", label = label } or nil,
            tooltip = hasTooltip and tooltip or nil,
        })
    end

    if dock and hasDockPanel then
        local splitX = vertical and 0 or math.min(left, width * 0.45)
        local splitY = vertical and height * 0.48 or 0
        registerRegion("pomodoro.bar.quickAction", 0, 0,
            vertical and width or splitX, vertical and splitY or height,
            action, actionLabel, actionLabel)
        local panelLabel = l10n.tr("lua_widget.pomodoro.open_panel")
        registerRegion("pomodoro.bar.openPanel", splitX, splitY,
            width - splitX, height - splitY,
            "pomodoro.openPanel", panelLabel, panelLabel .. " · " .. stateText)
    elseif dock then
        registerRegion("pomodoro.bar", 0, 0, width, height,
            action, actionLabel, actionLabel .. " · " .. stateText)
    else
        registerRegion("pomodoro.bar", 0, 0, width, height, nil, nil, stateText)
    end
end

local function buildView(context)
    loadStyle()
    local config = loadConfig()
    local palette = getPalette()
    local width = context.layoutSize.width
    local height = context.layoutSize.height
    local state = getState()
    local remaining = remainingSeconds(config, nowSeconds())
    local activePhase = state
    if state == "paused" then
        activePhase = storage.get("prevState") or "work"
    end
    if activePhase ~= "break" then activePhase = "work" end
    local accent = activePhase == "break" and
        config.breakColor or config.workColor
    local sessions = getSessions()
    local sessionsInSet = sessions % config.longBreakInterval
    local completedInSet = sessionsInSet
    if sessions > 0 and completedInSet == 0 then
        completedInSet = config.longBreakInterval
    end

    local inPanel = context.surface == "panel" or context.surface == "popover"
    local panelInkAligned = inPanel and widget.hasFeature("view.text.inkAlignment") or nil
    local vertical = inPanel or height > width * 1.05
    local short = math.min(width, height)
    local padding = short * 0.06
    local availableWidth = width - padding * 2
    local infoGap = short * 0.035
    local majorGap = short * 0.07
    local buttonGap = short * 0.03
    local statusHeight = short * 0.14
    local timeFont = short * (inPanel and 0.24 or 0.20)
    local progressHeight = short * 0.025
    local buttonHeight = short * (inPanel and 0.20 or 0.22)

    local subline = ""
    if activePhase == "work" then
        subline = l10n.tr("lua_widget.pomodoro.round_current",
            sessionsInSet + 1, config.longBreakInterval)
    else
        subline = l10n.tr("lua_widget.pomodoro.round_completed",
            completedInSet, config.longBreakInterval)
    end
    local label = stateLabel(state) .. subline
    local timeText = formatTime(remaining)
    local actionFont

    local function actionButton(id, buttonLabel, height,
        background, foreground, primary)
        return view.button({
            key = id,
            label = buttonLabel,
            width = "fill",
            height = height,
            fontSize = actionFont,
            bold = primary,
            textAlign = "center",
            verticalAlign = inPanel and "center" or nil,
            textInkAligned = panelInkAligned,
            textWrap = inPanel and "wrap" or nil,
            maxLines = inPanel and 2 or nil,
            action = { id = id },
            events = {
                contextMenu = { id = "pomodoro.menu", scope = "component" },
            },
            accessibility = {
                role = "button",
                label = buttonLabel,
            },
            style = {
                background = background,
                foreground = foreground,
                cornerRadius = height * 0.32,
            },
            hoverStyle = { opacity = 0.88 },
            pressedStyle = { opacity = 0.74 },
        })
    end

    local primaryId, primaryLabel = primaryAction(state)
    local secondaryAction
    if state == "idle" then
        secondaryAction = { "pomodoro.reset",
            l10n.tr("lua_widget.pomodoro.reset_count") }
    elseif state == "paused" then
        secondaryAction = { "pomodoro.stop",
            l10n.tr("lua_widget.pomodoro.stop") }
    else
        secondaryAction = { "pomodoro.skip",
            l10n.tr("lua_widget.pomodoro.skip") }
    end

    local timeGlyphs = math.max(1, #timeText)
    local timeWidthFactor = timeGlyphs * 0.55 +
        math.max(0, timeGlyphs - 1) * 0.018
    local infoWidth
    local actionWidth
    if vertical then
        infoWidth = availableWidth * 0.90
        actionWidth = availableWidth * 0.88
    else
        local sharedWidth = availableWidth - majorGap
        local maximumTimeWidth = sharedWidth * 0.70
        timeFont = math.min(timeFont, maximumTimeWidth / timeWidthFactor)
        local requiredTimeWidth = timeFont * timeWidthFactor
        infoWidth = math.max(sharedWidth * 0.56, requiredTimeWidth)
        actionWidth = sharedWidth - infoWidth
    end
    local timeLetterSpacing = timeFont * 0.018
    local requiredTimeWidth = math.max(timeFont,
        timeGlyphs * timeFont * 0.55 +
            math.max(0, timeGlyphs - 1) * timeLetterSpacing)
    infoWidth = math.max(infoWidth, requiredTimeWidth)
    local timeHeight = timeFont * 1.18
    local statusFont = math.min(short * 0.055, infoWidth * 0.075)
    local buttonWidth = inPanel and (actionWidth - buttonGap) / 2 or actionWidth
    actionFont = math.min(short * 0.065, buttonWidth * 0.15)
    local progressWidth = infoWidth * 0.76

    local status = view.badge({
        key = "pomodoro.state",
        text = label,
        width = "auto",
        height = statusHeight,
        padding = { horizontal = statusHeight * 0.42 },
        fontSize = statusFont,
        bold = true,
        textAlign = "center",
        verticalAlign = inPanel and "center" or nil,
        textInkAligned = panelInkAligned,
        style = {
            background = palette.statusSurface,
            foreground = accent,
            cornerRadius = statusHeight / 2,
        },
    })
    local timer = view.text({
        key = "pomodoro.time",
        text = timeText,
        width = "auto",
        minWidth = requiredTimeWidth,
        height = timeHeight,
        flexShrink = 0,
        fontSize = timeFont,
        bold = true,
        textAlign = "center",
        verticalAlign = inPanel and "center" or nil,
        textInkAligned = panelInkAligned,
        textWrap = "noWrap",
        overflowText = "clip",
        letterSpacing = timeLetterSpacing,
        style = { foreground = palette.text },
    })
    local progressBar = view.progressBar({
        key = "pomodoro.progress",
        width = progressWidth,
        height = progressHeight,
        thickness = progressHeight,
        value = progress(config, remaining),
        trackOpacity = 1,
        fillOpacity = 1,
        style = {
            background = palette.track,
            foreground = accent,
            cornerRadius = progressHeight / 2,
        },
        accessibility = {
            role = "progressbar",
            label = label,
        },
    })

    local overviewHeight = statusHeight + timeHeight + progressHeight + infoGap * 2
    local overview = view.column({
        key = "pomodoro.overview",
        width = infoWidth,
        minWidth = infoWidth,
        height = overviewHeight,
        flexShrink = 0,
        gap = infoGap,
        alignItems = "center",
        justifyContent = "center",
        children = { status, timer, progressBar },
    })
    local actionLayout = inPanel and view.row or view.column
    local actions = actionLayout({
        key = "pomodoro.actions",
        width = actionWidth,
        height = inPanel and buttonHeight or buttonHeight * 2 + buttonGap,
        gap = buttonGap,
        alignItems = "stretch",
        justifyContent = "center",
        children = {
            actionButton(primaryId, primaryLabel, buttonHeight,
                accent, palette.text, true),
            actionButton(secondaryAction[1], secondaryAction[2], buttonHeight,
                palette.button, palette.muted, false),
        },
    })

    -- The popup header already moves the content area below the frame center.
    -- Leave a little extra room below the controls to center the countdown.
    local content = {
        key = "pomodoro.surface",
        width = "fill",
        height = "fill",
        padding = inPanel and { horizontal = padding, top = padding, bottom = padding + infoGap } or padding,
        gap = majorGap,
        alignItems = "center",
        justifyContent = "center",
        events = {
            doubleClick = { id = "pomodoro.reset" },
            contextMenu = { id = "pomodoro.menu", scope = "component" },
        },
        accessibility = {
            role = "group",
            label = l10n.tr("lua_widget.pomodoro.name"),
        },
        children = { overview, actions },
    }
    return vertical and view.column(content) or view.row(content)
end

local function event(_context, model, value)
    if value.kind == "schedule" then
        if value.id == "visual" or value.id == "deadline" then
            reconcile(model, true, value.id == "deadline")
        end
        return
    end
    if value.kind == "task.complete" then
        local key = tostring(value.taskId or "")
        if model.notificationTasks[key] then
            model.notificationTasks[key] = nil
            if not value.ok then
                widget.log("warn", "notification.show failed: " ..
                    tostring(value.error))
            end
        end
        return
    end
    if value.kind == "environment" then
        updateTitle()
        return
    end
    if value.kind ~= "action" then return end
    if value.id == "pomodoro.openPanel" and hasDockPanel then
        widget.openPanel({
            title = l10n.tr("lua_widget.pomodoro.name"),
            width = PANEL_WIDTH,
            height = PANEL_HEIGHT,
        })
    elseif value.id == "pomodoro.sound" then
        if not soundEnabled() and widget.hasFeature("settings.permissionOnEnable") and
            not widget.hasPermission("audio.playback") then
            widget.openSettings()
            return
        end
        storage.set("soundEnabled", not soundEnabled())
        widget.invalidate()
    else
        dispatchAction(model, value.id)
    end
end

local function menu(_context, _model, request)
    if request.id ~= "pomodoro.menu" then return nil end
    local state = getState()
    local items = {}
    if state == "idle" then
        items[#items + 1] = {
            id = "pomodoro.start",
            label = l10n.tr("lua_widget.pomodoro.start"),
            icon = fluent.play,
            iconFont = "fluent",
        }
    elseif state == "paused" then
        items[#items + 1] = {
            id = "pomodoro.resume",
            label = l10n.tr("lua_widget.pomodoro.resume"),
            icon = fluent.play,
            iconFont = "fluent",
        }
        items[#items + 1] = {
            id = "pomodoro.stop",
            label = l10n.tr("lua_widget.pomodoro.stop"),
            icon = fluent.stop,
            iconFont = "fluent",
        }
    else
        items[#items + 1] = {
            id = "pomodoro.pause",
            label = l10n.tr("lua_widget.pomodoro.pause"),
            icon = fluent.pause,
            iconFont = "fluent",
        }
        items[#items + 1] = {
            id = "pomodoro.skip",
            label = l10n.tr("lua_widget.pomodoro.skip"),
            icon = fluent.next,
            iconFont = "fluent",
        }
        items[#items + 1] = {
            id = "pomodoro.stop",
            label = l10n.tr("lua_widget.pomodoro.stop"),
            icon = fluent.stop,
            iconFont = "fluent",
        }
    end
    items[#items + 1] = { type = "separator" }
    items[#items + 1] = {
        id = "pomodoro.reset",
        label = l10n.tr("lua_widget.pomodoro.reset_count"),
        icon = fluent.reset,
        iconFont = "fluent",
    }
    items[#items + 1] = {
        id = "pomodoro.sound",
        label = l10n.tr("lua_widget.pomodoro.sound") .. "\t" ..
            (soundEnabled() and l10n.tr("menu.status.on") or l10n.tr("menu.status.off")),
        icon = fluent.speaker, iconFont = "fluent",
        keepOpen = widget.hasFeature("interaction.contextMenu.keepOpen"),
    }
    return ui.menu(items)
end

local function migrateStorage(oldVersion, newVersion)
    if oldVersion >= 2 or newVersion < 2 then return end
    local state = getState()
    if state ~= "work" and state ~= "break" then
        storage.set("startedAtEpoch", "0")
        return
    end

    local oldStart = tonumber(storage.get("startTime"))
    local currentMilliseconds = time.now()
    local currentSeconds = math.floor(currentMilliseconds / 1000)
    if not oldStart or oldStart < 0 or oldStart >= 86400 then
        storage.set("startedAtEpoch", tostring(currentSeconds))
        return
    end
    local parts = time.parts(currentMilliseconds)
    local secondsSinceMidnight = parts.hour * 3600 + parts.min * 60 + parts.sec
    local elapsed = secondsSinceMidnight - oldStart
    if elapsed < 0 then elapsed = elapsed + 86400 end
    storage.set("startedAtEpoch", tostring(currentSeconds - elapsed))
end

descriptor = {
    name = l10n.tr("lua_widget.pomodoro.name"),
    useCustomStyle = true,
    followPersonalizationDefault = true,
    bottomBarHover = false,
    bg = 0x151A21,
    border = 0xFFFFFF,
    alpha = 0.42,
    gradientEndA = 0.30,
    settings = settings,
    setup = setup,
    view = buildView,
    panel = hasDockPanel and buildView or nil,
    statusBar = hasBarDrawing and widget.hasFeature("view.surface.popover") and {
        glyph = fluent.timer,
        size = barSize,
        render = renderBar,
        panel = buildView,
        panelWidth = PANEL_WIDTH,
        panelHeight = PANEL_HEIGHT,
    } or nil,
    dock = hasBarDrawing and { size = barSize, render = renderBar } or nil,
    event = event,
    menu = menu,
    migrateStorage = migrateStorage,
}

return widget.define(descriptor)
