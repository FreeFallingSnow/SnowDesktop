-- The bed, kitten and their hit regions share a 200 x 200 design space.
local function canvas(x, y, scale)
    local c = {x = x, y = y, scale = scale}

    function c.at(dx, dy, ratio)
        return canvas(x + dx * scale, y + dy * scale, scale * (ratio or 1))
    end

    -- First pair moves the pen. A segment has zero, one or two control points
    -- before its endpoint (straight line, quadratic or cubic Bezier).
    function c.path(points, fill, stroke, width, alpha)
        local commands = {}
        for i, point in ipairs(points) do
            local n = #point
            local cmd = {
                op = i == 1 and "move" or n == 2 and "line" or n == 4 and "quadratic" or "cubic",
                x = x + point[n - 1] * scale, y = y + point[n] * scale,
            }
            if n >= 4 then
                cmd.x1, cmd.y1 = x + point[1] * scale, y + point[2] * scale
            end
            if n == 6 then
                cmd.x2, cmd.y2 = x + point[3] * scale, y + point[4] * scale
            end
            commands[i] = cmd
        end
        if fill then commands[#commands + 1] = {op = "close"} end
        draw.path(commands, {fillColor = fill, strokeColor = stroke,
            thickness = (width or 1) * scale, alpha = alpha or 1})
    end

    function c.dot(cx, cy, r, color, alpha)
        draw.circle(x + cx * scale, y + cy * scale, r * scale, color, alpha or 1)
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

    function c.region(key, cx, cy, w, h, radius, label, action, drag)
        interaction.region({
            key = key, cursor = "hand", dragWindow = drag,
            shape = {type = "roundedRect", x = x + (cx - w / 2) * scale, y = y + (cy - h / 2) * scale,
                width = w * scale, height = h * scale, radius = radius * scale},
            events = {click = {id = action}},
            tooltip = not drag and widget.hasFeature("interaction.tooltip") and label or nil,
            accessibility = {role = "button", label = label},
        })
    end

    return c
end

return function()
    local w, h = layout.contentWidth(), layout.contentHeight()
    local side = math.min(w, h)
    return canvas((w - side) / 2, (h - side) / 2, side / 200)
end
