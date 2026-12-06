local spectrum = module.require("modules/spectrum.lua")
local audioAnalysis

local DEFAULT_COLOR = 0xFFFFFF
local CAPTURE_BINS = 128
local settingsEvents = widget.hasFeature("settings.changeEvent")
local hasDock = widget.hasFeature("widget.bar") and widget.hasFeature("draw.immediate")

local settings = {
    presets = {
        {
            id = "transparent",
            label = l10n.tr(
                "workshop.audio_spectrum.preset_transparent"),
            default = true,
            values = {
                bg = 0x000000,
                border = 0x000000,
                alpha = 0,
                borderAlpha = 0,
                gradientEndA = 0,
                glassEnabled = false,
                acrylicEnabled = false,
            },
        },
    },
    groups = {
        {
            id = "appearance",
            label = l10n.tr("workshop.audio_spectrum.settings_group"),
            description = l10n.tr(
                "workshop.audio_spectrum.settings_group_help"),
            collapsible = false,
        },
    },
    fields = {
        {
            key = "bar_color",
            label = l10n.tr("workshop.audio_spectrum.bar_color"),
            description = l10n.tr(
                "workshop.audio_spectrum.bar_color_help"),
            agentDescription = "Sets the frequency bar color. Without a saved color, " ..
                "the desktop uses white and Dock uses its contrasting foreground.",
            type = "color",
            default = DEFAULT_COLOR,
            group = "appearance",
        },
        {
            key = "bar_count",
            label = l10n.tr("workshop.audio_spectrum.bar_count"),
            description = l10n.tr(
                "workshop.audio_spectrum.bar_count_help"),
            agentDescription = "Sets the frequency bar count from 16 to 128. Dock can " ..
                "combine adjacent frequencies when the available length is too short to separate every bar.",
            type = "range",
            min = 16,
            max = 128,
            step = 16,
            default = 64,
            group = "appearance",
        },
        {
            key = "vertical_alignment",
            label = l10n.tr(
                "workshop.audio_spectrum.vertical_alignment"),
            description = l10n.tr(
                "workshop.audio_spectrum.vertical_alignment_help"),
            type = "select",
            options = { "bottom", "center", "top" },
            optionLabels = {
                l10n.tr("workshop.audio_spectrum.align_bottom"),
                l10n.tr("workshop.audio_spectrum.align_center"),
                l10n.tr("workshop.audio_spectrum.align_top"),
            },
            default = "bottom",
            group = "appearance",
        },
        {
            key = "sensitivity",
            label = l10n.tr("workshop.audio_spectrum.sensitivity"),
            description = l10n.tr(
                "workshop.audio_spectrum.sensitivity_help"),
            type = "range",
            min = 0.5,
            max = 3.0,
            step = 0.1,
            default = 1.5,
            group = "appearance",
        },
    },
}

local statusKeys = {
    permission = "workshop.audio_spectrum.permission",
    notPresent = "workshop.audio_spectrum.not_present",
    unavailable = "workshop.audio_spectrum.unavailable",
}

local function readConfig()
    return {
        color = spectrum.color(storage.get("bar_color"), DEFAULT_COLOR),
        barCount = spectrum.binCount(storage.get("bar_count")),
        alignment = spectrum.alignment(
            storage.get("vertical_alignment")),
        sensitivity = spectrum.sensitivity(storage.get("sensitivity")),
    }
end

local function applyConfig(model)
    local config = readConfig()
    local countChanged = config.barCount ~= model.barCount
    local sensitivityChanged = config.sensitivity ~= model.sensitivity
    model.color = config.color
    model.barCount = config.barCount
    model.alignment = config.alignment
    model.sensitivity = config.sensitivity
    if countChanged then
        model.values = spectrum.zeroes(config.barCount)
    end
    return countChanged or sensitivityChanged, countChanged
end

local function capture(model, force, reset)
    local snapshot = audioAnalysis:value() or {}
    local status = spectrum.status(snapshot)
    local timestamp = tonumber(snapshot.timestamp) or 0
    local changed = force or timestamp ~= model.lastTimestamp or
        status ~= model.status
    model.status = status
    model.lastTimestamp = timestamp
    if not changed then return end
    if model.preview and status == "ready" then
        model.values = spectrum.preview(
            model.barCount, model.sensitivity)
    elseif status == "silent" then
        model.values = spectrum.zeroes(model.barCount)
    elseif snapshot.available and type(snapshot.value) == "table" and
        type(snapshot.value.spectrum) == "table" then
        local deviceReset = reset or snapshot.value.deviceChanged == true
        model.rangeEnd = spectrum.adaptiveRange(snapshot.value.spectrum,
            deviceReset and nil or model.rangeEnd)
        model.values = spectrum.smooth(model.values,
            snapshot.value.spectrum, model.sensitivity, model.barCount,
            deviceReset, model.rangeEnd)
    else
        model.values = spectrum.zeroes(model.barCount)
    end
end

local function hasSavedColor()
    for _, key in ipairs(storage.keys()) do
        if key == "bar_color" then return true end
    end
    return false
end

local function setup(context)
    local config = readConfig()
    audioAnalysis = data.subscribe("audio.output.analysis", {
        features = { "spectrum" },
        updateHz = 60,
        spectrumBins = CAPTURE_BINS,
        whenHidden = "pause",
    })
    local model = {
        color = config.color,
        defaultColor = hasDock and not hasSavedColor(),
        barCount = config.barCount,
        alignment = config.alignment,
        sensitivity = config.sensitivity,
        values = spectrum.zeroes(config.barCount),
        status = "warming",
        lastTimestamp = nil,
        rangeEnd = CAPTURE_BINS,
        preview = context.preview == true,
    }
    capture(model, true, true)
    return model
end

local function dataSeriesStyle(model)
    return {
        foreground = model.color,
    }
end

local function dataSeriesAccessibility(hidden)
    return {
        label = l10n.tr("workshop.audio_spectrum.spectrum_label"),
        hidden = hidden == true,
    }
end

local function centeredSpectrumNode(model, values, padding)
    local width = math.max(0, layout.contentWidth() - padding * 2)
    local height = math.max(0, layout.contentHeight() - padding * 2)
    local row = model.centeredRow
    if row and model.centeredWidth == width and model.centeredPadding == padding and
        #row.children == #values and row.children[1].style.background == model.color then
        for index, value in ipairs(values) do
            row.children[index].height = height * value
        end
        row.accessibility.label = l10n.tr("workshop.audio_spectrum.spectrum_label")
        return row
    end
    local slot = width / #values
    local gap = math.min(2, slot * 0.2)
    local children = {}
    local style = {
        background = model.color,
        opacity = 0.94,
        cornerRadius = 0,
    }
    for index, value in ipairs(values) do
        -- One complete rectangle avoids a translucent seam where two
        -- separately antialiased halves meet on a fractional pixel.
        children[index] = view.box({
            key = "audio-spectrum.centered.bar." .. index,
            width = slot - gap,
            height = height * value,
            style = style,
            accessibility = { hidden = true },
        })
    end
    row = view.row({
        key = "audio-spectrum.centered",
        width = "fill",
        height = "fill",
        padding = {
            left = padding + gap * 0.5,
            right = padding + gap * 0.5,
            top = padding,
            bottom = padding,
        },
        gap = gap,
        alignItems = "center",
        accessibility = dataSeriesAccessibility(false),
        children = children,
    })
    model.centeredRow, model.centeredWidth, model.centeredPadding = row, width, padding
    return row
end

local function spectrumNode(model)
    local padding = layout.vmin(5)
    local values = spectrum.display(model.values, model.barCount)
    local plan = spectrum.seriesPlan(model.alignment)
    if plan.mirror then
        return centeredSpectrumNode(model, values, padding)
    end
    local function properties(key, seriesValues, hidden, trackOpacity)
        return {
            key = key,
            values = seriesValues,
            width = "fill",
            height = "fill",
            padding = padding,
            fillOpacity = 0.94,
            trackOpacity = trackOpacity,
            min = plan.minimum,
            max = plan.maximum,
            style = dataSeriesStyle(model),
            accessibility = dataSeriesAccessibility(hidden),
        }
    end

    if plan.renderer == "spectrum" then
        return view.spectrum(properties(
            "audio-spectrum.bars", values, false, nil))
    end

    if plan.negate then values = spectrum.negate(values) end
    return view.barChart(properties(
        "audio-spectrum.bars", values, false, 1))
end

local function statusNode(status)
    local key = statusKeys[status] or statusKeys.unavailable
    return view.text({
        key = "audio-spectrum.status",
        text = l10n.tr(key),
        width = "fill",
        height = "fill",
        padding = layout.vmin(8),
        fontSize = layout.vmin(10),
        textAlign = "center",
        verticalAlign = "center",
        textWrap = "wrap",
        maxLines = 2,
        style = { foreground = "textSecondary" },
    })
end

local function refreshSpectrum(model)
    local force, reset = false, false
    if not settingsEvents or model.configChanged then
        force, reset = applyConfig(model)
        model.configChanged = false
    end
    capture(model, force, reset)
    return model.status == "ready" or model.status == "silent" or
        model.status == "warming" or model.status == "stale"
end

local function viewTree(_context, model)
    if refreshSpectrum(model) then return spectrumNode(model) end
    return statusNode(model.status)
end

local function measureDock(context)
    local size = context.logicalSize
    local thickness = context.orientation == "vertical" and size.width or size.height
    return math.max(72, math.min(240, 3 * thickness))
end

local function renderDock(context, model)
    local width, height = layout.width(), layout.height()
    local vertical = context.orientation == "vertical"
    local length, depth = width, height
    if vertical then length, depth = height, width end
    local scale = context.dpi.scaleX
    local padding = math.min(6 * scale, depth * 0.13)
    local innerLength, innerDepth = length - 2 * padding, depth - 2 * padding
    if innerLength <= 0 or innerDepth <= 0 then return end

    local theme = widget.theme()
    local foreground = theme and theme.contentTheme == 1 and 0x18222A or DEFAULT_COLOR
    if not refreshSpectrum(model) then
        local text = l10n.tr(statusKeys[model.status] or statusKeys.unavailable)
        local font = math.min(12 * scale, innerDepth * 0.40)
        local roomWidth, roomHeight = width - 2 * padding, height - 2 * padding
        local metrics = draw.measureText(text, font, roomWidth)
        draw.text(math.max(padding, (width - metrics.width) / 2),
            math.max(padding, (height - metrics.height) / 2), text, font,
            foreground, roomWidth, false, false, roomHeight)
        return
    end

    local color = model.defaultColor and foreground or model.color
    local values = spectrum.dockValues(model.values, model.barCount, innerLength, scale)
    local slot = innerLength / #values
    local gap = math.min(2 * scale, slot * 0.24)
    local leading = model.alignment == (vertical and "bottom" or "top")
    for index, value in ipairs(values) do
        local along = padding + (index - 1) * slot + gap / 2
        local barDepth = math.min(innerDepth, math.max(1, innerDepth * value))
        local across = padding
        if model.alignment == "center" then
            across = across + (innerDepth - barDepth) / 2
        elseif not leading then
            across = across + innerDepth - barDepth
        end
        if vertical then
            draw.rect(across, along, barDepth, slot - gap, color, 0, 0.94)
        else
            draw.rect(along, across, slot - gap, barDepth, color, 0, 0.94)
        end
    end
end

local function event(_context, model, value)
    if value.kind == "environment" then
        widget.setTitle(l10n.tr("workshop.audio_spectrum.name"))
    elseif value.kind == "settings.changed" then
        model.configChanged = true
        if hasDock then model.defaultColor = not hasSavedColor() end
    end
end

local function dispose()
    if audioAnalysis then audioAnalysis:unsubscribe() end
    audioAnalysis = nil
end

return widget.define({
    name = l10n.tr("workshop.audio_spectrum.name"),
    useCustomStyle = true,
    showTitle = false,
    -- Match the default host-managed transparent preset before instance
    -- appearance storage is materialized.
    bg = 0x000000,
    border = 0x000000,
    alpha = 0,
    borderAlpha = 0,
    gradientEndA = 0,
    glassEnabled = false,
    settings = settings,
    setup = setup,
    view = viewTree,
    dock = hasDock and {
        size = measureDock,
        render = renderDock,
    } or nil,
    event = event,
    dispose = dispose,
})
