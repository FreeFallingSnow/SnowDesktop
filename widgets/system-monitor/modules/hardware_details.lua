local json = module.require("modules/json.lua")
local M = {}

function M.quantity(value, unit, digits)
    if type(value) ~= "number" or value ~= value or math.abs(value) == math.huge then return nil end
    return l10n.formatNumber(value, { maximumFractionDigits = digits or 1 }) .. " " .. unit
end

function M.liteMonitorCpu(body)
    local ok, root = pcall(json.decode, body)
    if not ok or type(root) ~= "table" or type(root.items) ~= "table" then return nil end
    local cpu = {}
    for _, item in ipairs(root.items) do
        if type(item) == "table" and type(item.v) == "string" then
            local text = item.v:match("^%s*([+-]?[%d.,]+)%s*$")
            local value = text and tonumber((text:gsub(",", ".")))
            if value then
                if item.k == "CPU.Temp" and item.u == "°C" and value > 0 and value <= 150 then
                    cpu.temperature = value
                elseif item.k == "CPU.Clock" and item.u == "GHz" and value > 0 and value <= 15 then
                    cpu.frequency = value
                elseif item.k == "CPU.Power" and item.u == "W" and value >= 0 and value <= 1500 then
                    cpu.power = value
                end
            end
        end
    end
    return next(cpu) and cpu or nil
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
