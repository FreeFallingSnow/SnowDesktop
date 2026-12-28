-- Only persist the four unfiltered views. Never store request rows or raw replies.
local M = {}

-- One string per plotted bucket/group keeps the typed snapshot within the
-- storage node limit. API labels and IDs have already had controls removed.
local function packRows(rows)
    local packed = {}
    for i, row in ipairs(rows) do
        packed[i] = table.concat({ row.tokens, row.calls, row.cost or "", row.unpriced,
            row.label or "", row.id or "", row.name or "" }, "\t")
    end
    return packed
end

local function finite(text)
    local value = tonumber(text)
    if value and value > -math.huge and value < math.huge then return value end
end

local function unpackRows(packed, grouped)
    local rows = {}
    for i, line in ipairs(packed) do
        local tokens, calls, cost, unpriced, label, id, name =
            line:match("^([^\t]*)\t([^\t]*)\t([^\t]*)\t([^\t]*)\t([^\t]*)\t([^\t]*)\t([^\t]*)$")
        if not tokens or (grouped and (id == "" or name == "")) then return nil end
        local row = {
            tokens = finite(tokens), calls = finite(calls), cost = finite(cost), unpriced = finite(unpriced),
            label = label ~= "" and label or nil, id = id ~= "" and id or nil, name = name ~= "" and name or nil,
        }
        if not row.tokens or not row.calls or not row.unpriced or (cost ~= "" and not row.cost) then return nil end
        rows[i] = row
    end
    return rows
end

function M.save(period, key, totals, data)
    local snapshot = {
        version = 1, key = key, at = time.now(), totals = totals,
        series = packRows(data.series), providers = packRows(data.providers), models = packRows(data.models),
    }
    -- A large catalog can exceed the typed value budget. The live cache still works.
    return storage.set("usageRange." .. period, snapshot)
end

function M.load(period, key)
    local saved = storage.get("usageRange." .. period)
    if type(saved) ~= "table" or saved.version ~= 1 or saved.key ~= key
        or type(saved.at) ~= "number" or saved.at > time.now() then return nil end
    local data = saved.totals
    if type(data) ~= "table" then return nil end
    for _, field in ipairs({ "tokens", "calls", "input", "output", "cache", "errors", "retried", "unpriced" }) do
        if type(data[field]) ~= "number" then return nil end
    end
    if (data.cost ~= nil and type(data.cost) ~= "number")
        or (data.hit ~= nil and type(data.hit) ~= "number") then return nil end
    data.series = unpackRows(saved.series, false)
    data.providers = unpackRows(saved.providers, true)
    data.models = unpackRows(saved.models, true)
    if not data.series or not data.providers or not data.models then return nil end
    return { data = data, providers = data.providers, updatedAt = time.monotonic() - (time.now() - saved.at) }
end

return M
