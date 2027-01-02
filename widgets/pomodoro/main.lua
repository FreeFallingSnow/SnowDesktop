local sound = resource.audio("sound")

-- pomodoro/main.lua - API v2 Pomodoro timer with background deadlines
local DEFAULT_WORK_COLOR = 0xFF6347
local DEFAULT_BREAK_COLOR = 0x4ECDC4
local PANEL_WIDTH = 264
local PANEL_HEIGHT = 192
local DIAL_DIAMETER = 150

-- Both bar entry points use the dial's own margins. Keep the host's
-- outside-click and Escape dismissal when the title bar is hidden.
local function panelOptions(options)
    options.showHeader = false
    options.padding = 0
    options.dismissOnOutside = true
    options.dismissOnEscape = true
    return options
end

local function dockPanelOptions()
    return panelOptions({
        title = l10n.tr("lua_widget.pomodoro.name"),
        width = PANEL_WIDTH,
        height = PANEL_HEIGHT,
    })
end

local fluent = {
    speaker = utf8.char(0xEB42), -- speaker_2_20_regular
    muted = utf8.char(0xEB4A), -- speaker_mute_20_regular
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

local function soundLabel(enabled, separator)
    return l10n.tr("lua_widget.pomodoro.sound") .. separator ..
        (enabled and l10n.tr("menu.status.on") or l10n.tr("menu.status.off"))
end

local function playSound()
    if soundEnabled() and widget.hasPermission("audio.playback") then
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
    if not widget.hasPermission("notification.post") then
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
            tooltip = tooltip,
        })
    end

    if dock then
        local splitX = vertical and 0 or math.min(left, width * 0.45)
        local splitY = vertical and height * 0.48 or 0
        registerRegion("pomodoro.bar.quickAction", 0, 0,
            vertical and width or splitX, vertical and splitY or height,
            action, actionLabel, actionLabel)
        local panelLabel = l10n.tr("lua_widget.pomodoro.open_panel")
        registerRegion("pomodoro.bar.openPanel", splitX, splitY,
            width - splitX, height - splitY,
            "pomodoro.openPanel", panelLabel, panelLabel .. " · " .. stateText)
    else
        registerRegion("pomodoro.bar", 0, 0, width, height, nil, nil, stateText)
    end
end

local function secondaryAction(state)
    if state == "idle" then
        return "pomodoro.reset", l10n.tr("lua_widget.pomodoro.reset_count"), fluent.reset
    elseif state == "paused" then
        return "pomodoro.stop", l10n.tr("lua_widget.pomodoro.stop"), fluent.stop
    end
    return "pomodoro.skip", l10n.tr("lua_widget.pomodoro.skip"), fluent.next
end

local function timerActions(state, unit, vertical)
    local span = DIAL_DIAMETER * unit
    local primarySize, secondarySize = 52 * unit, 42 * unit
    local gap = (span - primarySize - 2 * secondarySize) / 2
    local darkInk = widget.theme().contentTheme == 1
    local function button(primary, id, title, glyph)
        local size = primary and primarySize or secondarySize
        return view.iconButton({
            key = id, width = size, height = size,
            glyph = glyph, iconFont = "fluent", glyphInkCentered = true,
            fontSize = size / 2,
            action = { id = id }, tooltip = title,
            events = {
                contextMenu = { id = "pomodoro.menu", scope = "component" },
            },
            accessibility = { role = "button", label = title },
            style = {
                cornerRadius = size / 2,
                background = primary and "textPrimary" or nil,
                foreground = primary and (darkInk and 0xFFFFFF or 0x182033) or "textPrimary",
            },
            hoverStyle = { opacity = 0.84 },
            pressedStyle = { opacity = 0.66 },
        })
    end

    local enabled = soundEnabled()
    local layoutActions = vertical and view.column or view.row
    return layoutActions({
        key = "pomodoro.actions",
        width = vertical and primarySize or span,
        height = vertical and span or primarySize,
        alignItems = "center", justifyContent = "center", gap = gap,
        children = {
            button(false, "pomodoro.sound", soundLabel(enabled, " · "),
                enabled and fluent.speaker or fluent.muted),
            button(true, primaryAction(state)),
            button(false, secondaryAction(state)),
        },
    })
end

local function roundMarkers(timer, unit, height)
    local dots = {}
    for i = 1, timer.interval do
        local current = timer.working and i == timer.completed + 1
        dots[i] = view.box({
            key = "pomodoro.round." .. i,
            width = (current and 14 or 5) * unit, height = 5 * unit,
            style = {
                background = current and timer.accent or "textPrimary",
                cornerRadius = 2.5 * unit,
                opacity = (current or i <= timer.completed) and 1 or 0.25,
            },
        })
    end
    return view.row({
        key = "pomodoro.rounds", width = 116 * unit, height = height * unit,
        alignItems = "center", justifyContent = "center", gap = 5 * unit,
        tooltip = timer.label, children = dots,
    })
end

local function timerReadout(timer, unit, linear)
    local function textLine(key, text, size, height, width, weight, color)
        return view.text({
            key = key, text = text, width = width * unit, height = height * unit,
            fontSize = size * unit, fontWeight = weight,
            textInkAligned = true, verticalAlign = "center", textAlign = "center",
            textWrap = "noWrap", style = { foreground = color },
        })
    end

    local longTime = #timer.time > 5
    local fontSize = linear and (longTime and 41 or 50) or (longTime and 32 or 39)
    local status = textLine("pomodoro.state", timer.status, 12,
        20, 112, 500, "textSecondary")
    local time = textLine("pomodoro.time", timer.time, fontSize, linear and 56 or 50,
        linear and 144 or 134, 600, "textPrimary")
    local rounds = roundMarkers(timer, unit, linear and 14 or 18)
    local size = (linear and 144 or DIAL_DIAMETER) * unit
    local thickness = (linear and 4 or 11) * unit
    local meter = linear and view.progressBar or view.progressRing
    local progressNode = meter({
        key = "pomodoro.elapsed", width = size, height = linear and thickness or size,
        thickness = thickness, value = timer.progress,
        trackOpacity = 0.16, fillOpacity = 1,
        style = {
            background = "textPrimary", foreground = timer.accent,
            cornerRadius = thickness / 2,
        },
        accessibility = { role = "progressbar", label = timer.label },
    })
    if linear then
        return view.column({
            key = "pomodoro.linear", width = size, height = 112 * unit,
            alignItems = "center", justifyContent = "center", gap = 6 * unit,
            children = { status, time, progressNode, rounds },
        })
    end

    -- The ring starts at twelve o'clock. Round both ends and leave a
    -- single starting dot when the timer has not yet advanced.
    local function cap(key, fraction)
        local angle = 2 * math.pi * fraction
        local radius = (size - thickness) / 2
        return view.shape({
            key = key, shape = "circle", width = thickness, height = thickness,
            offset = { x = radius * (1 + math.sin(angle)), y = radius * (1 - math.cos(angle)) },
            style = { background = timer.accent },
        })
    end
    return view.stack({
        key = "pomodoro.dial", width = size, height = size,
        children = {
            progressNode,
            cap("pomodoro.startPoint", 0),
            cap("pomodoro.endPoint", timer.progress),
            view.column({
                key = "pomodoro.readout", width = size, height = size, gap = 2 * unit,
                alignItems = "center", justifyContent = "center",
                children = { status, time, rounds },
            }),
        },
    })
end

local function buildView(context)
    loadStyle()
    local config = loadConfig()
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

    local subline = ""
    if activePhase == "work" then
        subline = l10n.tr("lua_widget.pomodoro.round_current",
            sessionsInSet + 1, config.longBreakInterval)
    else
        subline = l10n.tr("lua_widget.pomodoro.round_completed",
            completedInSet, config.longBreakInterval)
    end
    local status = stateLabel(state)
    local timer = {
        status = status, label = status .. subline,
        time = formatTime(remaining), progress = progress(config, remaining),
        accent = accent, interval = config.longBreakInterval,
        working = activePhase == "work",
        completed = activePhase == "work" and sessionsInSet or completedInSet,
    }
    local content = {
        key = "pomodoro.surface",
        width = "fill",
        height = "fill",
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
    }
    local panel = context.surface == "panel" or context.surface == "popover"
    local side = width > height * 1.05
    local linear = not panel and width >= height * 1.55
    local vertical = side and width < height * 2.4
    local unit, actionUnit
    if linear then
        unit = math.min(width / (vertical and 222 or 354), height / 128)
        -- Align the buttons to the visible label and round markers.
        actionUnit = vertical and unit * 102 / DIAL_DIAMETER or unit
    else
        -- Both layouts use the same diameter for the dial and the
        -- full button span, including the two gaps.
        unit = side and math.min(width / 254, height / 194)
            or math.min(width / 188, height / 246)
        actionUnit = unit
    end
    content.gap = (side and 18 or 12) * unit
    content.children = {
        timerReadout(timer, unit, linear),
        timerActions(state, actionUnit, vertical),
    }
    return side and view.row(content) or view.column(content)
end

local function event(context, model, value)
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
    if value.id == "pomodoro.openPanel" then
        widget.openSurface(context.orientation == "vertical" and "dock-panel-vertical" or "dock-panel")
    elseif value.id == "pomodoro.sound" then
        if not soundEnabled() and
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
        label = soundLabel(soundEnabled(), "\t"),
        icon = fluent.speaker, iconFont = "fluent",
        keepOpen = true,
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
    bg = 0x151A21,
    border = 0xFFFFFF,
    alpha = 0.42,
    gradientEndA = 0.30,
    settings = settings,
    setup = setup,
    view = buildView,
    panel = buildView,
    surfaceOptions = function(context, _, surface, variant)
        if variant ~= nil then return nil end
        if context.surface == "dock" and (surface == "dock-panel" or surface == "dock-panel-vertical") then
            return dockPanelOptions()
        end
        return nil
    end,
    statusBar = {
        glyph = fluent.timer,
        size = barSize,
        render = renderBar,
        panel = buildView,
        panelWidth = PANEL_WIDTH,
        panelHeight = PANEL_HEIGHT,
        panelOptions = panelOptions({}),
    },
    dock = { size = barSize, render = renderBar },
    event = event,
    menu = menu,
    migrateStorage = migrateStorage,
}

return widget.define(descriptor)
