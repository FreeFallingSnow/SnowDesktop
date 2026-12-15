-- Artwork and interaction regions use the same local coordinates.
local function canvas(x, y, scale, direction)
    direction = direction or 1
    local sx = scale * direction
    local c = {x = x, y = y, scale = scale}

    function c.at(dx, dy, ratio)
        return canvas(x + dx * sx, y + dy * scale, scale * (ratio or 1), direction)
    end

    function c.mirror(width)
        return canvas(x + width * sx, y, scale, -direction)
    end

    -- First pair moves the pen. A segment has zero, one or two control points
    -- before its endpoint (straight line, quadratic or cubic Bezier).
    function c.path(points, fill, stroke, width, alpha)
        local commands = {}
        for i, point in ipairs(points) do
            local n = #point
            local cmd = {
                op = i == 1 and "move" or n == 2 and "line" or n == 4 and "quadratic" or "cubic",
                x = x + point[n - 1] * sx, y = y + point[n] * scale,
            }
            if n >= 4 then
                cmd.x1, cmd.y1 = x + point[1] * sx, y + point[2] * scale
            end
            if n == 6 then
                cmd.x2, cmd.y2 = x + point[3] * sx, y + point[4] * scale
            end
            commands[i] = cmd
        end
        if fill then commands[#commands + 1] = {op = "close"} end
        draw.path(commands, {fillColor = fill, strokeColor = stroke,
            thickness = (width or 1) * scale, alpha = alpha or 1})
    end

    function c.dot(cx, cy, r, color, alpha)
        draw.circle(x + cx * sx, y + cy * scale, r * scale, color, alpha or 1)
    end

    function c.oval(cx, cy, w, h, color, stroke, width, alpha)
        local u, v = w * 0.552285, h * 0.552285
        c.path({
            {cx - w, cy}, {cx - w, cy - v, cx - u, cy - h, cx, cy - h},
            {cx + u, cy - h, cx + w, cy - v, cx + w, cy},
            {cx + w, cy + v, cx + u, cy + h, cx, cy + h},
            {cx - u, cy + h, cx - w, cy + v, cx - w, cy},
        }, color, stroke, width, alpha)
    end

    function c.region(key, cx, cy, w, h, radius, label, events, drag)
        interaction.region({
            key = key, cursor = "hand", dragWindow = drag,
            shape = {type = "roundedRect", x = x + cx * sx - w * scale / 2, y = y + (cy - h / 2) * scale,
                width = w * scale, height = h * scale, radius = radius * scale},
            events = events,
            tooltip = not drag and widget.hasFeature("interaction.tooltip") and label or nil,
            accessibility = {role = "button", label = label},
        })
    end

    return c
end

return function(width, height)
    local w, h = layout.contentWidth(), layout.contentHeight()
    width, height = width or 200, height or 200
    local scale = math.min(w / width, h / height)
    return canvas((w - width * scale) / 2, (h - height * scale) / 2, scale)
end
