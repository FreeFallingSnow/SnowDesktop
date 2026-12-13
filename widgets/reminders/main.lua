-- reminders/main.lua - API v2 transactional local ToDo list
local descriptor
local taskLayout = module.require("modules/task_layout.lua")
local taskPriority = module.require("modules/task_priority.lua")
local taskOrder = module.require("modules/task_order.lua")

local EDGE_FADE = widget.hasFeature("draw.clip.edgeFade")
local hasKeyboardFocus = widget.hasFeature("interaction.keyboard")
local hasBar = widget.hasFeature("widget.bar") and widget.hasFeature("draw.text.inkAlignment")
local PANEL_WIDTH = 360
local PANEL_HEIGHT = 336

local function componentMetrics()
    local row = ui.metrics().layoutRowHeight
    local scale = row / 28
    return {
        layoutRowHeight = row,
        spacingXs = 4 * scale,
        spacingSm = 8 * scale,
        spacingMd = 12 * scale,
        spacingLg = 16 * scale,
        captionFontSize = 10 * scale,
        bodyFontSize = 12 * scale,
        titleFontSize = 14 * scale,
        controlFontSize = 12 * scale,
        iconSize = 16 * scale,
        controlRadius = 8 * scale,
        strokeWidth = scale,
    }
end

local fluent = {
    taskList = utf8.char(0xEC99),
    addTask = utf8.char(0xF788),
    delete = utf8.char(0xF34C),
    clear = utf8.char(0xF201),
    complete = utf8.char(0xE309),
    reset = utf8.char(0xF19F),
    edit = utf8.char(0xE70F),
    urgency = utf8.char(0xF40B), -- Flag 20 Regular
    sort = utf8.char(0xF18A), -- Arrow Sort 20 Regular
    autoSort = utf8.char(0xF190), -- Arrow Sync 20 Regular
}

local settings = {
    fields = {
        {
            key = "showCompleted",
            agentDescription = "Includes completed reminders when the component builds its list.",
            label = l10n.tr("lua_widget.reminders.show_completed"),
            type = "bool",
            default = true,
        },
        {
            key = "fontScale",
            agentDescription = "Scales the text and text-related layout metrics of reminder rows.",
            label = l10n.tr("lua_widget.common.font_scale"),
            type = "int",
            default = 100,
            min = 70,
            max = 135,
        },
    },
}

local function trim(value)
    return (value or ""):gsub("^%s+", ""):gsub("%s+$", "")
end

local function taskTextKey(id)
    return "task_" .. id .. "_text"
end

local function legacyTaskDoneKey(id)
    return "task_" .. id .. "_done"
end

local function loadOrder()
    local ids = {}
    local raw = storage.get("order") or ""
    for id in string.gmatch(raw, "[^,]+") do
        if string.match(id, "^%d+$") then
            ids[#ids + 1] = id
        end
    end
    return ids
end

local function loadDoneIds()
    local done = {}
    local raw = storage.get("doneIds") or ""
    for id in string.gmatch(raw, "[^,]+") do
        if string.match(id, "^%d+$") then done[id] = true end
    end
    return done
end

local function setOrRemove(tx, key, value)
    if value == "" then tx:remove(key) else tx:set(key, value) end
end

local function saveOrder(tx, ids)
    setOrRemove(tx, "order", table.concat(ids, ","))
end

local function saveDoneIds(tx, ids, done)
    local ordered = {}
    for _, id in ipairs(ids) do
        if done[id] then ordered[#ordered + 1] = id end
    end
    setOrRemove(tx, "doneIds", table.concat(ordered, ","))
end

local function loadPriorities()
    return taskPriority.decode(storage.get("priorities"))
end

local function savePriorities(tx, ids, priorities)
    setOrRemove(tx, "priorities", taskPriority.encode(ids, priorities))
end

local function automaticSorting()
    return storage.get("autoSort") == "1"
end

local function loadTasks(includeCompleted)
    local tasks = {}
    local done = loadDoneIds()
    local priorities = loadPriorities()
    for _, id in ipairs(loadOrder()) do
        local text = storage.get(taskTextKey(id))
        if text ~= nil then
            local task = { id = id, text = text, done = done[id] == true,
                priority = priorities[id] or taskPriority.normal }
            if includeCompleted or not task.done then
                tasks[#tasks + 1] = task
            end
        end
    end
    return automaticSorting() and taskPriority.sort(tasks) or taskPriority.groupCompleted(tasks)
end

local function moveTask(id, beforeId)
    if automaticSorting() then return end
    local ids = taskOrder.move(loadTasks(true), id, beforeId)
    if not ids then return end
    storage.transaction(function(tx)
        saveOrder(tx, ids)
    end)
end

local function sortByPriority()
    local ids = {}
    for _, task in ipairs(taskPriority.sort(loadTasks(true))) do ids[#ids + 1] = task.id end
    storage.transaction(function(tx) saveOrder(tx, ids) end)
end

local function toggleAutomaticSorting()
    -- Save the current visible order when disabling, so rows do not jump back.
    local enabled = not automaticSorting()
    local ids = {}
    for _, task in ipairs(loadTasks(true)) do ids[#ids + 1] = task.id end
    storage.transaction(function(tx)
        tx:set("autoSort", enabled and "1" or "0")
        if not enabled then saveOrder(tx, ids) end
    end)
end

local function setTaskPriority(id, level)
    if level == nil or level < 0 or level > 3 or level % 1 ~= 0 or
        storage.get(taskTextKey(id)) == nil then return end
    local ids = loadOrder()
    local exists = false
    for _, current in ipairs(ids) do
        if current == id then exists = true; break end
    end
    if not exists then return end
    local priorities = loadPriorities()
    priorities[id] = level
    storage.transaction(function(tx)
        savePriorities(tx, ids, priorities)
    end)
end

local function priorityLabels()
    return {
        [3] = l10n.tr("lua_widget.reminders.priority_urgent"),
        [2] = l10n.tr("lua_widget.reminders.priority_high"),
        [1] = l10n.tr("lua_widget.reminders.priority_normal"),
        [0] = l10n.tr("lua_widget.reminders.priority_low"),
    }
end

local function taskCounts()
    local total = 0
    local completed = 0
    for _, task in ipairs(loadTasks(true)) do
        total = total + 1
        if task.done then completed = completed + 1 end
    end
    return total, completed
end

local function addDraft()
    local text = trim(storage.get("draft") or "")
    local ids = loadOrder()
    if text == "" then return false end

    local nextId = math.max(1, tonumber(storage.get("nextId")) or 1)
    local id = tostring(nextId)
    while storage.get(taskTextKey(id)) ~= nil do
        nextId = nextId + 1
        id = tostring(nextId)
    end
    ids[#ids + 1] = id
    storage.transaction(function(tx)
        tx:set(taskTextKey(id), text)
        saveOrder(tx, ids)
        tx:set("nextId", tostring(nextId + 1))
        tx:remove("draft")
    end)
    return true
end

local function toggleTask(id)
    local ids = loadOrder()
    local done = loadDoneIds()
    done[id] = not done[id]
    storage.transaction(function(tx)
        saveDoneIds(tx, ids, done)
    end)
end

local function deleteTask(id)
    local ids = loadOrder()
    local done = loadDoneIds()
    local priorities = loadPriorities()
    local kept = {}
    for _, current in ipairs(ids) do
        if current ~= id then kept[#kept + 1] = current end
    end
    done[id] = nil
    storage.transaction(function(tx)
        tx:remove(taskTextKey(id))
        saveOrder(tx, kept)
        saveDoneIds(tx, kept, done)
        savePriorities(tx, kept, priorities)
    end)
end

local function clearCompleted()
    local ids = loadOrder()
    local done = loadDoneIds()
    local priorities = loadPriorities()
    local kept = {}
    local removed = {}
    for _, id in ipairs(ids) do
        if done[id] then
            removed[#removed + 1] = id
        else
            kept[#kept + 1] = id
        end
    end
    storage.transaction(function(tx)
        for _, id in ipairs(removed) do tx:remove(taskTextKey(id)) end
        saveOrder(tx, kept)
        tx:remove("doneIds")
        savePriorities(tx, kept, priorities)
    end)
end

local function setAllCompleted(doneValue)
    local ids = loadOrder()
    local done = {}
    if doneValue then
        for _, id in ipairs(ids) do done[id] = true end
    end
    storage.transaction(function(tx)
        saveDoneIds(tx, ids, done)
    end)
end

local function migrateStorage(oldVersion, newVersion)
    local migrateDoneState = oldVersion < 2 and newVersion >= 2
    local migrateSelectionState = oldVersion < 3 and newVersion >= 3
    if not migrateDoneState and not migrateSelectionState then return end

    local ids = {}
    local done = {}
    if migrateDoneState then
        ids = loadOrder()
        for _, id in ipairs(ids) do
            if storage.get(legacyTaskDoneKey(id)) == "1" then
                done[id] = true
            end
        end
    end
    storage.transaction(function(tx)
        if migrateDoneState then
            for _, id in ipairs(ids) do
                tx:remove(legacyTaskDoneKey(id))
            end
            saveDoneIds(tx, ids, done)
        end
        if migrateSelectionState then tx:remove("selectedId") end
    end)
end

local function getPalette()
    local theme = widget.theme()
    if theme and theme.contentTheme == 1 then
        return {
            text = 0x000000, muted = 0x000000, completed = 0x6F6F6F,
            accent = 0x000000, add = 0x000000, card = 0x000000,
            inputText = 0x000000, placeholder = 0x000000,
            inputBg = 0x000000, inputBorder = 0x000000,
            inputFocus = 0x000000, delete = 0x000000,
            priorities = { [3] = 0xDC2626, [2] = 0xD97706,
                [1] = 0xFFFFFF, [0] = 0x6B7280 },
        }
    end
    return {
        text = 0xFFFFFF, muted = 0xFFFFFF, completed = 0xA8A8A8,
        accent = 0xFFFFFF, add = 0xFFFFFF, card = 0xFFFFFF,
        inputText = 0xFFFFFF, placeholder = 0xFFFFFF,
        inputBg = 0xFFFFFF, inputBorder = 0xFFFFFF,
        inputFocus = 0xFFFFFF, delete = 0xFFFFFF,
        priorities = { [3] = 0xF04452, [2] = 0xF5A623,
            [1] = 0xFFFFFF, [0] = 0x9CA3AF },
    }
end

local function fontScale()
    local value = tonumber(storage.get("fontScale"))
    if value then return math.max(70, math.min(135, value)) / 100 end
    local legacy = math.max(11, math.min(20,
        tonumber(storage.get("fontSize")) or 15))
    return legacy / 15
end

local function showCompleted()
    return storage.get("showCompleted") ~= "0"
end

local function setup()
    widget.setTitle(l10n.tr("lua_widget.reminders.name"))
    return { editingTaskId = nil, selectedId = nil }
end

local function cancelDrag(model)
    model.drag = nil
    model.scrollStep = nil
    schedule.cancel("tasks.dragScroll")
    schedule.cancel("tasks.dragTimeout")
end

local function dragEvents(id)
    return {
        pointerDown = { id = "task.dragStart", value = id },
        pointerMove = { id = "task.dragMove", value = id },
        pointerUp = { id = "task.dragEnd", value = id },
    }
end

local function clipShape(shape, viewport)
    local x, y = shape.x, shape.y
    local width, height = shape.width, shape.height
    if shape.type == "circle" then
        x, y = x - shape.radius, y - shape.radius
        width, height = shape.radius * 2, shape.radius * 2
    end
    local left = math.max(x, viewport.x)
    local top = math.max(y, viewport.y)
    local right = math.min(x + width, viewport.x + viewport.width)
    local bottom = math.min(y + height, viewport.y + viewport.height)
    if right <= left or bottom <= top then return nil end
    if left == x and top == y and right == x + width and
        bottom == y + height then return shape end
    return { type = "rect", x = left, y = top,
        width = right - left, height = bottom - top }
end

local function registerRegion(key, shape, cursor, events, accessibility,
    enabled, viewport, capturePointer)
    -- Drawing clips do not clip immediate-mode hit regions in the host.
    if viewport then shape = clipShape(shape, viewport) end
    if not shape then return end
    interaction.region({
        key = key,
        shape = shape,
        cursor = cursor,
        events = events,
        accessibility = accessibility,
        enabled = enabled ~= false,
        capturePointer = capturePointer == true,
    })
end

local function render(context, model)
    local inPanel = context.surface == "panel" or context.surface == "popover"
    if (context.surface or "desktop") == "desktop" and not context.selected then
        model.selectedId = nil
        model.editingTaskId = nil
        cancelDrag(model)
    end
    -- A newly requested editor receives focus only after its first frame.
    -- Subsequent clicks can move focus without dispatching a task action.
    if model.editingTaskId and not model.editFocusPending and hasKeyboardFocus
        and not interaction.isFocused("edit-task-" .. model.editingTaskId) then
        model.editingTaskId = nil
    end
    model.editFocusPending = nil
    if model.selectedId and not model.editingTaskId and hasKeyboardFocus
        and interaction.isFocused("new-task") then
        model.selectedId = nil
    end
    local autoSort = automaticSorting()
    if model.drag and (autoSort or not interaction.isPressed("task.row." .. model.drag.id)) then
        cancelDrag(model)
    end
    local w = layout.contentWidth()
    local h = layout.contentHeight()
    local metrics = componentMetrics()
    local unit = metrics.strokeWidth
    local function px(value) return value * unit end
    local gap = inPanel and metrics.spacingXs or metrics.spacingSm
    local palette = getPalette()
    local urgencyLabels = priorityLabels()
    local scale = fontScale()
    local fontSize = metrics.bodyFontSize * scale
    local inputFont = metrics.controlFontSize * scale
    local smallFont = metrics.captionFontSize * scale
    local titleFont = metrics.titleFontSize * scale
    local total = taskCounts()

    -- The popup host already insets its content rectangle.
    local contentInset = inPanel and 0 or metrics.spacingSm
    local inputY = contentInset
    local addSize = metrics.layoutRowHeight
    local inputW = math.max(unit,
        w - contentInset * 2 - addSize - gap)
    local draft = storage.get("draft") or ""
    -- The host text area reserves eight logical pixels for its scrollbar.
    local scrollbarReserve = 8
    local inputPlaceholder = l10n.tr("lua_widget.reminders.add_placeholder")
    local inputLineHeight = draw.measureText(inputPlaceholder,
        math.max(9, inputFont), 0, false).height
    -- Center the first line in a standard row and reuse that inset horizontally.
    local inputPadding = math.max(metrics.spacingXs,
        (metrics.layoutRowHeight - inputLineHeight) / 2)
    local inputText = draft == "" and inputPlaceholder or draft
    local draftMetrics = draw.measureText(inputText .. " ", math.max(9, inputFont),
        math.max(unit, inputW - inputPadding * 2 - scrollbarReserve), false)
    local inputH = math.min(
        math.max(metrics.layoutRowHeight, draftMetrics.height + inputPadding * 2),
        math.max(metrics.layoutRowHeight, math.min(metrics.layoutRowHeight * 3, h / 3)))
    control.textArea({
        key = "new-task",
        storageKey = "draft",
        shape = { type = "rect", x = contentInset, y = inputY,
            width = inputW, height = inputH },
        placeholder = inputPlaceholder,
        fontSize = inputFont,
        textColor = palette.inputText,
        placeholderColor = palette.placeholder,
        backgroundColor = palette.inputBg,
        borderColor = palette.inputBorder,
        focusedBorderColor = palette.inputFocus,
        backgroundAlpha = 0.065,
        focusedBackgroundAlpha = 0.11,
        borderAlpha = 0.10,
        focusedBorderAlpha = 0.75,
        radius = metrics.controlRadius,
        padding = inputPadding,
        borderThickness = metrics.strokeWidth,
        selectAll = false,
        liveUpdate = true,
        maxBytes = 4096,
        events = { submit = { id = "task.add" } },
    })

    local addEnabled = trim(storage.get("draft") or "") ~= ""
    local addX = contentInset + inputW + gap
    local addY = inputY + (inputH - addSize) / 2
    local addKey = "task.add"
    local addHovered = interaction.isHovered(addKey)
    if addHovered and addEnabled then
        draw.circle(addX + addSize / 2, addY + addSize / 2,
            addSize / 2, palette.add, 0.10)
    end
    local addCx = addX + addSize / 2
    local addCy = addY + addSize / 2
    local arm = addSize * 0.27
    local halfStroke = px(3) / 2
    -- Fill one outline so the disabled alpha is applied only once at the center.
    draw.path({
        { op = "move", x = addCx - halfStroke, y = addCy - arm },
        { op = "line", x = addCx + halfStroke, y = addCy - arm },
        { op = "line", x = addCx + halfStroke, y = addCy - halfStroke },
        { op = "line", x = addCx + arm, y = addCy - halfStroke },
        { op = "line", x = addCx + arm, y = addCy + halfStroke },
        { op = "line", x = addCx + halfStroke, y = addCy + halfStroke },
        { op = "line", x = addCx + halfStroke, y = addCy + arm },
        { op = "line", x = addCx - halfStroke, y = addCy + arm },
        { op = "line", x = addCx - halfStroke, y = addCy + halfStroke },
        { op = "line", x = addCx - arm, y = addCy + halfStroke },
        { op = "line", x = addCx - arm, y = addCy - halfStroke },
        { op = "line", x = addCx - halfStroke, y = addCy - halfStroke },
        { op = "close" },
    }, { fillColor = palette.add, alpha = addEnabled and 1.0 or 0.28 })
    registerRegion(addKey, {
        type = "circle", x = addCx, y = addCy, radius = addSize / 2,
    }, "hand", { click = { id = "task.add" } }, {
        role = "button", label = l10n.tr("lua_widget.reminders.add_task"),
    }, addEnabled)

    local listTop = math.min(h,
        inputY + inputH + metrics.spacingXs)
    local listBottom = h - (inPanel and 0 or metrics.spacingXs)
    local viewportH = math.max(unit, listBottom - listTop)
    -- The scroll viewport reaches the component edge; card spacing is inside it.
    local viewportShape = { type = "rect", x = 0, y = listTop,
        width = w, height = viewportH }
    model.viewport = viewportShape
    model.dragThreshold = metrics.spacingXs
    registerRegion("tasks.background", viewportShape, "default", {
        click = { id = "task.clearSelection" },
        contextMenu = { id = "task.menu", scope = "component" },
    }, { role = "list", label = l10n.tr("lua_widget.reminders.name") })

    local baseCardH = math.max(unit, metrics.layoutRowHeight)
    local rowGap = metrics.spacingXs
    local tasks = loadTasks(showCompleted())
    if #tasks == 0 then
        local hint = total > 0 and
            l10n.tr("lua_widget.reminders.completed_hidden") or
            l10n.tr("lua_widget.reminders.empty_hint")
        local emptyTitle = total > 0 and
            l10n.tr("lua_widget.reminders.all_done") or
            l10n.tr("lua_widget.reminders.empty")
        local titleMetrics = draw.measureText(emptyTitle, titleFont, 0, true)
        local hintMetrics = draw.measureText(hint, smallFont, 0, false)
        local emptyGap = metrics.spacingXs
        local emptyBlockH = titleMetrics.height + emptyGap +
            hintMetrics.height
        local emptyTop = listTop + math.max(0,
            (viewportH - emptyBlockH) / 2)
        draw.text(math.max(contentInset, (w - titleMetrics.width) / 2),
            emptyTop, emptyTitle, titleFont, palette.text,
            math.min(w - contentInset * 2, titleMetrics.width + px(2)), true,
            true, 0, 0.78)
        draw.text(math.max(contentInset, (w - hintMetrics.width) / 2),
            emptyTop + titleMetrics.height + emptyGap,
            hint, smallFont, palette.muted,
            math.min(w - contentInset * 2, hintMetrics.width + px(2)), false,
            true, 0, 0.62)
        return
    end

    local checkboxSize = math.min(fontSize + metrics.spacingSm,
        baseCardH - metrics.spacingSm)
    local checkboxX = contentInset + metrics.spacingSm
    local deleteSize = metrics.iconSize
    local deleteX = w - contentInset - deleteSize - metrics.spacingSm
    local textX = checkboxX + checkboxSize + metrics.spacingSm
    local editorW = math.max(unit, deleteX - textX - metrics.spacingSm)
    local editPadding = metrics.spacingXs / 2
    local textW = math.max(unit, editorW - scrollbarReserve)
    local rows, contentHeight = taskLayout.build(tasks, draw.measureText,
        textW, fontSize, baseCardH, metrics.spacingXs, rowGap,
        l10n.tr("lua_widget.reminders.untitled"))
    local singleLineHeight = draw.measureText(" ", fontSize, 0, false).height
    local scroll = interaction.scroll({
        key = "tasks.scroll",
        shape = viewportShape,
        contentHeight = contentHeight > viewportH and math.ceil(contentHeight) or 0,
    })
    if model.drag and model.drag.active and model.scrollStep then
        scroll.offset = interaction.setScrollOffset("tasks.scroll",
            math.floor(scroll.offset + model.scrollStep + 0.5))
        model.scrollStep = nil
    end
    model.rows = rows
    model.scrollOffset = scroll.offset
    model.scrollAmount = baseCardH
    model.scrollMaximum = scroll.maximum
    local first, last = taskLayout.visibleRange(rows, scroll.offset, viewportH)
    local selectedId = model.selectedId

    draw.pushClip(0, listTop, w, viewportH,
        EDGE_FADE and { scroll = scroll, fadeLength = metrics.layoutRowHeight * 0.5 } or nil)
    for index = first, last do
        local row = rows[index]
        local task = row.task
        local cardH = row.height
        local cardY = listTop + row.top - scroll.offset
        local cardW = w - contentInset * 2
        local rowKey = "task.row." .. task.id
        local selected = task.id == selectedId
        local rowHovered = interaction.isHovered(rowKey)
        draw.rect(contentInset, cardY, cardW, cardH, palette.card,
            metrics.controlRadius,
            selected and 0.105 or (rowHovered and 0.08 or 0.055))
        if selected then
            local inset = px(1.2)
            draw.strokeRect(contentInset + inset, cardY + inset,
                cardW - inset * 2, cardH - inset * 2, palette.accent,
                math.max(0, metrics.controlRadius - inset),
                metrics.strokeWidth, 0.42)
        end
        local events = autoSort and {} or dragEvents(task.id)
        events.click = { id = "task.select", value = task.id }
        events.doubleClick = { id = "task.edit", value = task.id }
        events.contextMenu = { id = "task.menu", value = task.id }
        if not (model.drag and model.drag.active and model.drag.id == task.id) then
            registerRegion(rowKey, {
                type = "roundedRect", x = contentInset, y = cardY,
                width = cardW, height = cardH,
                radius = metrics.controlRadius,
            }, "hand", events, { role = "listitem", label = task.text .. ", " ..
                urgencyLabels[task.priority] }, nil, viewportShape, not autoSort)
        end

        local checkboxY = cardY + (cardH - checkboxSize) / 2
        local checkboxKey = "task.toggle." .. task.id
        local checkboxHovered = interaction.isHovered(checkboxKey)
        draw.strokeRect(checkboxX, checkboxY, checkboxSize, checkboxSize,
            palette.priorities[task.priority], checkboxSize / 2, px(1.5),
            checkboxHovered and 1.0 or (task.done and 0.62 or 0.9))
        if task.done then
            local cx = checkboxX + checkboxSize / 2
            local cy = checkboxY + checkboxSize / 2
            draw.line(cx - checkboxSize * 0.24, cy,
                cx - checkboxSize * 0.06, cy + checkboxSize * 0.20,
                px(1.5), palette.accent, 1.0)
            draw.line(cx - checkboxSize * 0.06, cy + checkboxSize * 0.20,
                cx + checkboxSize * 0.28, cy - checkboxSize * 0.22,
                px(1.5), palette.accent, 1.0)
        end
        registerRegion(checkboxKey, {
            type = "circle", x = checkboxX + checkboxSize / 2,
            y = checkboxY + checkboxSize / 2,
            radius = checkboxSize / 2 + metrics.spacingXs,
        }, "hand", { click = { id = "task.toggle", value = task.id } }, {
            role = "checkbox", label = task.text,
        }, nil, viewportShape)

        local displayText = row.text
        local measured = row.measured
        local textY = cardY + math.max(0, (cardH - measured.height) / 2)
        -- Expand equally around the text so focus keeps its origin and wrap width.
        local editShape = clipShape({ type = "rect", x = textX - editPadding,
            y = textY - editPadding, width = editorW + 2 * editPadding,
            height = measured.height + 2 * editPadding }, viewportShape)
        local editing = selected and model.editingTaskId == task.id and
            editShape ~= nil
        if editing then
            control.textArea({
                key = "edit-task-" .. task.id,
                storageKey = taskTextKey(task.id),
                shape = editShape,
                fontSize = fontSize,
                textColor = palette.inputText,
                placeholder = l10n.tr("lua_widget.reminders.untitled"),
                placeholderColor = palette.placeholder,
                backgroundColor = palette.inputBg,
                borderColor = palette.inputBorder,
                focusedBorderColor = palette.inputFocus,
                backgroundAlpha = 0.0,
                focusedBackgroundAlpha = 0.0,
                borderAlpha = 0.0,
                focusedBorderAlpha = 0.0,
                radius = 0,
                padding = editPadding,
                borderThickness = metrics.strokeWidth,
                selectAll = true,
                liveUpdate = true,
                maxBytes = 4096,
            })
        else
            draw.text(textX, textY, displayText, fontSize,
                task.done and palette.completed or palette.text,
                textW, false, false)
            if task.done and measured.height <= singleLineHeight + unit then
                draw.line(textX, cardY + cardH / 2,
                    textX + math.min(textW, measured.width),
                    cardY + cardH / 2, metrics.strokeWidth,
                    palette.completed, 0.72)
            end
        end

        if selected then
            local deleteKey = "task.delete." .. task.id
            local deleteHovered = interaction.isHovered(deleteKey)
            if deleteHovered then
                draw.circle(deleteX + deleteSize / 2,
                    cardY + cardH / 2, deleteSize * 0.85,
                    palette.delete, 0.09)
            end
            draw.glyph(fluent.delete, deleteX + deleteSize / 2, cardY + cardH / 2,
                deleteSize, palette.delete, "fluent")
            registerRegion(deleteKey, {
                type = "rect", x = deleteX - metrics.spacingXs,
                y = cardY + (cardH - baseCardH) / 2,
                width = deleteSize + metrics.spacingSm, height = baseCardH,
            }, "hand", {
                click = { id = "task.delete", value = task.id },
            }, { role = "button",
                label = l10n.tr("lua_widget.reminders.delete_selected") },
                nil, viewportShape)
        end
    end
    local drag = model.drag
    if drag and drag.active then
        -- Keep the captured stable key alive even after scrolling its row out.
        registerRegion("task.row." .. drag.id, viewportShape, "hand",
            dragEvents(drag.id), { role = "listitem", label = drag.text },
            nil, nil, true)
        if taskOrder.contains(viewportShape, drag.x, drag.y) then
            local _, marker = taskOrder.target(rows, drag.id,
                drag.y - listTop + scroll.offset)
            if marker then
                local y = math.max(listTop + unit,
                    math.min(listBottom - unit, listTop + marker - scroll.offset))
                draw.line(contentInset + metrics.spacingXs, y,
                    w - contentInset - metrics.spacingXs, y,
                    px(2), palette.accent, 0.85)
            end
        end
    end
    draw.popClip()
end

local function updateDrag(model, value)
    local drag = model.drag
    if not drag or type(value.x) ~= "number" or type(value.y) ~= "number" then return end
    drag.x, drag.y = value.x, value.y
    model.scrollStep = nil
    if not drag.active and math.max(math.abs(drag.x - drag.startX),
        math.abs(drag.y - drag.startY)) >= (model.dragThreshold or 4) then
        drag.active = true
        model.selectedId = drag.id
        model.editingTaskId = nil
        schedule.every("tasks.dragScroll", 100, { whenHidden = "pause" })
    end
end

local function event(_context, model, value)
    if (value.kind == "visibility" and not value.visible) or value.kind == "resize" then
        cancelDrag(model)
        return
    end
    if value.kind == "environment" then
        cancelDrag(model)
        widget.setTitle(l10n.tr("lua_widget.reminders.name"))
        return
    end
    if value.kind == "schedule" then
        if value.id == "tasks.dragTimeout" or not model.drag then
            cancelDrag(model)
        elseif value.id == "tasks.dragScroll" and model.drag.active then
            model.scrollStep = nil
            local drag, viewport = model.drag, model.viewport
            if taskOrder.contains(viewport, drag.x, drag.y) then
                local edge = math.min(model.scrollAmount, viewport.height / 4)
                if drag.y < viewport.y + edge and model.scrollOffset > 0 then
                    model.scrollStep = -model.scrollAmount / 2
                elseif drag.y > viewport.y + viewport.height - edge and
                    model.scrollOffset < model.scrollMaximum then
                    model.scrollStep = model.scrollAmount / 2
                end
            end
        end
        return
    end
    local panel = value.kind == "panel" or value.kind == "popover"
    -- Gaps outside the list have no target. A real button must survive until click.
    local blankPress = value.kind == "pointer" and value.action == "pointerDown"
        and value.button == 1 and (not value.targetKey or value.targetKey == "tasks.background")
    if blankPress or (panel and (value.action == "closed" or value.action == "backgroundPress"))
        or (value.kind == "action" and value.id == "task.clearSelection") then
        cancelDrag(model)
        model.selectedId = nil
        model.editingTaskId = nil
        model.editFocusPending = nil
        return
    end
    if value.kind ~= "action" then return end
    if value.id == "task.openBarPanel" then
        widget.openPanel({
            title = l10n.tr("lua_widget.reminders.name"),
            width = PANEL_WIDTH,
            height = PANEL_HEIGHT,
        })
        return
    end
    if automaticSorting() and type(value.id) == "string" and value.id:match("^task%.drag") then
        cancelDrag(model)
        return
    end
    local id = value.value and tostring(value.value) or nil
    if value.id == "task.dragStart" and id and value.button == 1 then
        cancelDrag(model)
        model.suppressSelection = nil
        if taskOrder.contains(model.viewport, value.x, value.y) and
            storage.get(taskTextKey(id)) ~= nil then
            model.drag = { id = id, text = storage.get(taskTextKey(id)),
                startX = value.x, startY = value.y, x = value.x, y = value.y }
            schedule.after("tasks.dragTimeout", 30000)
        end
    elseif value.id == "task.dragMove" and model.drag and model.drag.id == id then
        if interaction.isPressed("task.row." .. id) then
            updateDrag(model, value)
        else
            cancelDrag(model)
        end
    elseif value.id == "task.dragEnd" and model.drag and model.drag.id == id then
        updateDrag(model, value)
        local drag = model.drag
        if drag.active then
            model.suppressSelection = true
            if value.button == 1 and not value.cancelled and
                taskOrder.contains(model.viewport, value.x, value.y) then
                local beforeId = taskOrder.target(model.rows, id,
                    value.y - model.viewport.y + model.scrollOffset)
                moveTask(id, beforeId)
            end
        end
        cancelDrag(model)
    elseif value.id == "task.add" then
        cancelDrag(model)
        -- Flush a still-focused editor before the button consumes its draft.
        if value.action ~= "submit" then control.blur("new-task") end
        if addDraft() then
            model.selectedId = nil
            model.editingTaskId = nil
        end
        if value.action == "submit" then control.focus("new-task") end
    elseif value.id == "task.select" and id then
        if model.suppressSelection then
            model.suppressSelection = nil
            return
        end
        model.selectedId = id
        model.editingTaskId = nil
    elseif value.id == "task.edit" and id then
        cancelDrag(model)
        model.selectedId = id
        model.editFocusPending = control.focus("edit-task-" .. id)
        model.editingTaskId = model.editFocusPending and id or nil
    elseif value.id == "task.toggle" and id then
        cancelDrag(model)
        model.editingTaskId = nil
        toggleTask(id)
    elseif value.id == "task.delete" and id then
        cancelDrag(model)
        model.selectedId = nil
        model.editingTaskId = nil
        deleteTask(id)
    elseif id and type(value.id) == "string" and
        value.id:match("^task%.priority%.[0-3]$") then
        cancelDrag(model)
        model.editingTaskId = nil
        setTaskPriority(id, tonumber(value.id:match("(%d)$")))
    elseif value.id == "task.focusAdd" then
        control.focus("new-task")
    elseif value.id == "task.sortPriority" or value.id == "task.autoSort" then
        cancelDrag(model)
        model.editingTaskId = nil
        if value.id == "task.autoSort" then toggleAutomaticSorting()
        elseif not automaticSorting() then sortByPriority() end
    elseif value.id == "task.clearCompleted" then
        cancelDrag(model)
        model.selectedId = nil
        model.editingTaskId = nil
        clearCompleted()
    elseif value.id == "task.setAll" then
        cancelDrag(model)
        model.editingTaskId = nil
        local total, completed = taskCounts()
        if total > 0 then setAllCompleted(completed < total) end
    end
end

local function appendSortMenu(items, total, keepOpen)
    items[#items + 1] = { type = "separator" }
    items[#items + 1] = {
        id = "task.sortPriority", label = l10n.tr("lua_widget.reminders.sort_priority"),
        icon = fluent.sort, iconFont = "fluent",
        enabled = total > 1 and not automaticSorting(),
    }
    items[#items + 1] = {
        id = "task.autoSort",
        label = l10n.tr("lua_widget.reminders.auto_sort") .. "\t" ..
            (automaticSorting() and l10n.tr("menu.status.on") or l10n.tr("menu.status.off")),
        icon = fluent.autoSort, iconFont = "fluent",
        keepOpen = keepOpen,
    }
end

local function menu(_context, model, request)
    if request.id ~= "task.menu" then return nil end
    cancelDrag(model)
    local keepOpen = widget.hasFeature("interaction.contextMenu.keepOpen")
    local total, completed = taskCounts()
    local taskId = request.value and tostring(request.value) or nil
    if taskId and storage.get(taskTextKey(taskId)) ~= nil then
        local currentPriority = loadPriorities()[taskId] or taskPriority.normal
        local labels = priorityLabels()
        local priorityItems = {}
        for level = 3, 0, -1 do
            priorityItems[#priorityItems + 1] = {
                id = "task.priority." .. level,
                label = labels[level],
                checked = currentPriority == level,
                keepOpen = keepOpen,
            }
        end
        local items = {
            {
                id = "task.edit",
                label = l10n.tr("lua_widget.reminders.edit_selected"),
                icon = fluent.edit,
                iconFont = "fluent",
            },
            {
                label = l10n.tr("lua_widget.reminders.priority"),
                icon = fluent.urgency,
                iconFont = "fluent",
                children = priorityItems,
            },
            {
                id = "task.delete",
                label = l10n.tr("lua_widget.reminders.delete_selected"),
                icon = fluent.delete,
                iconFont = "fluent",
            },
        }
        appendSortMenu(items, total, keepOpen)
        return ui.menu(items)
    end
    local items = {
        {
            id = "task.focusAdd",
            label = l10n.tr("lua_widget.reminders.add_task"),
            icon = fluent.addTask,
            iconFont = "fluent",
        },
    }
    appendSortMenu(items, total, keepOpen)
    items[#items + 1] = { type = "separator" }
    items[#items + 1] = {
        id = "task.clearCompleted",
        label = l10n.tr("lua_widget.reminders.clear_completed"),
        icon = fluent.clear,
        iconFont = "fluent",
        enabled = completed > 0,
    }
    items[#items + 1] = {
        id = "task.setAll",
        label = completed < total and
            l10n.tr("lua_widget.reminders.complete_all") or
            l10n.tr("lua_widget.reminders.reopen_all"),
        icon = completed < total and fluent.complete or fluent.reset,
        iconFont = "fluent",
        enabled = total > 0,
    }
    return ui.menu(items)
end

local function barSize(context)
    local thickness = context.logicalSize.height
    if context.orientation == "vertical" then return math.max(32, thickness) end
    return math.max(46, thickness)
end

local function renderBar(context)
    local width, height = layout.width(), layout.height()
    local vertical = context.orientation == "vertical"
    local thickness = vertical and width or height
    local scale = context.dpi.scaleX
    local total, completed = taskCounts()
    local count = tostring(total - completed)
    local tooltip = l10n.tr("lua_widget.reminders.unfinished_count", count)
    local color = widget.theme().contentTheme == 1 and 0x202020 or 0xFFFFFF
    local icon = context.surface == "dock" and fluent.addTask or fluent.taskList
    local iconSize = math.min(16 * scale, thickness * (vertical and 0.40 or 0.58))
    local inset = math.min(5 * scale, width * 0.11)
    local gap = math.min(6 * scale, thickness * 0.20)
    local iconAndGap = iconSize + gap
    local available = math.max(1, width - 2 * inset - (vertical and 0 or iconAndGap))
    local font = math.min(13 * scale, thickness * (vertical and 0.37 or 0.54))
    local measured = math.max(1, draw.measureText(count, font, 0, true).width + scale)
    local textWidth = math.min(available, measured)
    font = font * textWidth / measured
    local left = (width - iconAndGap - textWidth) / 2
    draw.glyph(icon, vertical and width / 2 or left + iconSize / 2,
        vertical and height * 0.29 or height / 2, iconSize, color, "fluent")
    draw.text(vertical and width / 2 or left + iconAndGap + textWidth / 2,
        vertical and height * 0.73 or height / 2,
        count, font, color, textWidth, true, true, nil, nil, nil,
        { x = "center", y = "center" })

    local events = { contextMenu = { id = "task.menu", scope = "component" } }
    local accessibility
    if context.surface == "dock" then
        events.click = { id = "task.openBarPanel" }
        local label = l10n.tr("lua_widget.reminders.add_task")
        accessibility = { role = "button", label = label }
        tooltip = label .. " · " .. tooltip
    end
    interaction.region({
        key = "task.bar",
        shape = { type = "rect", x = 0, y = 0, width = width, height = height },
        events = events,
        accessibility = accessibility,
        tooltip = widget.hasFeature("interaction.tooltip") and tooltip or nil,
    })
end

descriptor = {
    name = l10n.tr("lua_widget.reminders.name"),
    useCustomStyle = true,
    followPersonalizationDefault = true,
    showTitle = false,
    bottomBarHover = false,
    bg = 0x151A21,
    border = 0xFFFFFF,
    alpha = 0.42,
    borderAlpha = 0.18,
    gradientEndA = 0.28,
    settings = settings,
    setup = setup,
    render = render,
    panel = render,
    statusBar = hasBar and {
        glyph = fluent.taskList,
        size = barSize,
        render = renderBar,
        panel = render,
        panelWidth = PANEL_WIDTH,
        panelHeight = PANEL_HEIGHT,
    } or nil,
    dock = hasBar and widget.hasFeature("widget.panel") and {
        size = barSize,
        render = renderBar,
    } or nil,
    event = event,
    menu = menu,
    migrateStorage = migrateStorage,
}

return widget.define(descriptor)
