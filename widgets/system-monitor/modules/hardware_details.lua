local M = {}

function M.quantity(value, unit, digits)
    if type(value) ~= "number" or value ~= value or math.abs(value) == math.huge then return nil end
    return l10n.formatNumber(value, { maximumFractionDigits = digits or 1 }) .. " " .. unit
end

function M.device(list, id)
    if not id then return nil end
    for _, device in ipairs(list or {}) do
        if device.id == id then return device end
    end
end

function M.updateDaily(state, received, sent, day)
    if state.day ~= day then
        state.day, state.received, state.sent = day, 0, 0
        state.dirty = true
    elseif state.lastReceived and received >= state.lastReceived and sent >= state.lastSent then
        local down, up = received - state.lastReceived, sent - state.lastSent
        state.received, state.sent = state.received + down, state.sent + up
        state.dirty = state.dirty or down > 0 or up > 0
    end
    state.lastReceived, state.lastSent = received, sent
end

return M
