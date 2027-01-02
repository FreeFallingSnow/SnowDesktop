local missing = "—"
local freshnessMs = 5000

local function setup()
    local function source(topic, permission, options)
        if widget.hasPermission(permission) then
            return data.subscribe(topic, options or {maxAgeMs = 1000, whenHidden = "pause"})
        end
    end
    local performance = "system.performance.read"
    local telemetry = {maxAgeMs = 2000, whenHidden = "pause"}
    return {
        cpu = source("system.cpu", performance),
        gpu = source("system.gpu", performance, {maxAgeMs = 1000, whenHidden = "pause", includeDetails = true}),
        memory = source("system.memory", performance),
        cpuInfo = source("system.cpu.telemetry", performance, telemetry),
        gpuInfo = source("system.gpu.telemetry", performance, telemetry),
        traffic = source("system.network.traffic", "system.network.read"),
        disk = source("system.storage.io", "system.storage.read"),
    }
end

local units = {"B", "KiB", "MiB", "GiB", "TiB"}
local function bytes(n, speed)
    if not n then return missing end
    local i = 1
    while n >= 1024 and i < #units do n, i = n / 1024, i + 1 end
    if speed then n = math.floor(math.min(n, 999.9) * 10 + .5) / 10 end
    return string.format("%.1f ", n) .. units[i] .. (speed and "/s" or "")
end

local function percent(n)
    if not n or n < 0 or n > 100 then return missing end
    return tostring(math.floor(n + .5)) .. "%"
end

local function watts(n) return n and string.format("%.1f W", n) or missing end
local function degrees(n) return n and string.format("%.0f °C", n) or missing end
local function clock(n) return n and string.format("%.2f GHz", n / 1000) or missing end
local function current(handle)
    local snapshot = handle and handle:value()
    if not snapshot or not snapshot.available or snapshot.warmingUp or
        (snapshot.timestamp and snapshot.timestamp > 0 and time.now() - snapshot.timestamp > freshnessMs) then return {} end
    return snapshot.value or {}
end

local function gpuData(model)
    local adapters = current(model.gpu).adapters or {}
    local selected = storage.get("gpuAdapter")
    local gpu
    for _, item in ipairs(adapters) do
        if item.id == selected then gpu = item break end
        if not gpu or (item.dedicatedMemoryBytes or 0) > (gpu.dedicatedMemoryBytes or 0) then gpu = item end
    end
    return gpu or {}, adapters
end

local function gpuInfo(model, id)
    for _, item in ipairs(current(model.gpuInfo).adapters or {}) do
        if item.id == id then return item end
    end
    return {}
end

local function values(choice, model)
    if choice == "cpu" then
        local cpu, info = current(model.cpu), current(model.cpuInfo)
        return {{"CPU", percent(cpu.usagePercent)}, {"CPU", degrees(info.temperatureCelsius)}},
            cpu, info
    elseif choice == "gpu" then
        local gpu, adapters = gpuData(model)
        return {{"GPU", percent(gpu.usageAvailable and gpu.usagePercent)}, {"GPU", degrees(gpu.temperatureCelsius)}},
            gpu, gpuInfo(model, gpu.id), adapters
    elseif choice == "memory" then
        local memory, gpu = current(model.memory), gpuData(model)
        local vram = gpu.dedicatedUsageAvailable and (gpu.dedicatedMemoryBytes or 0) > 0 and
            100 * gpu.dedicatedUsedBytes / gpu.dedicatedMemoryBytes
        return {{"RAM", percent(memory.usagePercent)}, {"VRAM", percent(vram)}}, memory, gpu
    elseif choice == "processorPower" then
        local gpu = gpuData(model)
        return {{"CPU", watts(current(model.cpuInfo).packagePowerWatts)},
            {"GPU", watts(gpuInfo(model, gpu.id).powerWatts)}}, gpu
    elseif choice == "diskIo" then
        local io = current(model.disk)
        return {{l10n.tr("detail.diskRead"), bytes(io.readBytesPerSecond, true)},
            {l10n.tr("detail.diskWrite"), bytes(io.writeBytesPerSecond, true)}}, io
    end
    local network = current(model.traffic)
    return {{"↓", bytes(network.downloadBytesPerSecond, true)},
        {"↑", bytes(network.uploadBytesPerSecond, true)}}, network
end
return {
    freshnessMs = freshnessMs, setup = setup, current = current, gpuData = gpuData, gpuInfo = gpuInfo,
    values = values, bytes = bytes, watts = watts, clock = clock, degrees = degrees, percent = percent,
}
