local M = {}

M.order = { "cpu", "gpu", "memory", "vram", "battery", "disk", "network", "disk_io" }
M.rateFields = { network = { "download", "upload" }, disk_io = { "read", "write" } }
M.sharedHistory = { cpu=true, gpu=true, memory=true, vram=true, battery=true, network=true, disk_io=true }
M.sources = {
    cpu = { topic = "system.cpu", permission = "system.performance.read", age = 1000 },
    gpu = { topic = "system.gpu", permission = "system.performance.read", age = 1000 },
    memory = { topic = "system.memory", permission = "system.performance.read", age = 1000 },
    vram = { topic = "system.gpu", permission = "system.performance.read", age = 1000 },
    battery = { topic = "system.power", permission = "system.power.read", age = 2000 },
    disk = { topic = "system.storage.volumes", permission = "system.storage.read", age = 5000 },
    network = { topic = "system.network.traffic", permission = "system.network.read", age = 1000 },
    disk_io = { topic = "system.storage.io", permission = "system.storage.read", age = 1000 },
}
M.detailTopics = { cpu = "system.cpu.telemetry", gpu = "system.gpu.telemetry" }

function M.mode(value)
    return M.sources[value] and value or "cpu"
end

function M.number(value)
    return type(value) == "number" and value == value and value >= 0 and value < math.huge
end

function M.percent(value)
    return M.number(value) and math.min(100, value) or nil
end

function M.ratio(used, total)
    if not M.number(used) or not M.number(total) or total <= 0 then return nil end
    return math.min(100, used / total * 100)
end

function M.gpu(value, selected)
    local adapters = value and value.adapters or {}
    if selected and selected ~= "" then
        for _, item in ipairs(adapters) do
            if item.id == selected then return item end
        end
        for _, item in ipairs(adapters) do
            for _, alias in ipairs(item.aliasIds or {}) do
                if alias == selected then return item end
            end
        end
        return nil
    end
    local best
    for _, item in ipairs(adapters) do
        local capacity = M.number(item.dedicatedMemoryBytes) and item.dedicatedMemoryBytes or 0
        local previous = best and M.number(best.dedicatedMemoryBytes) and best.dedicatedMemoryBytes or 0
        if not best or capacity > previous or
                (capacity == previous and item.id < best.id) then best = item end
    end
    return best
end

local function readVolumes(out,volumes)
    out.volumes={}
    local used,total=0,0
    for _,item in ipairs(volumes) do
        if item.kind~="network" then
            local mount=item.mountPoint or ""
            local name=item.displayName or ""
            if name==mount or name==mount:gsub("[/\\]+$","") then name="" end
            local volume={source=mount~="" and mount or name,label=mount~="" and name or ""}
            if item.capacityAvailable and M.number(item.capacityBytes) and item.capacityBytes>0
                and M.number(item.freeBytes) then
                volume.total=item.capacityBytes
                volume.used=math.max(0,volume.total-item.freeBytes)
                volume.percent=M.ratio(volume.used,volume.total)
                used,total=used+volume.used,total+volume.total
            end
            out.volumes[#out.volumes+1]=volume
        end
    end
    if #out.volumes==0 then out.status="not_present";return end
    if #out.volumes==1 then out.source=out.volumes[1].source end
    out.used,out.total,out.percent=used,total,M.ratio(used,total)
end

function M.read(mode, snapshot, selected)
    selected = selected or ""
    if not snapshot then return { status = "unavailable" } end
    if not snapshot.available then
        local status = snapshot.error == "permissionDenied" and "permission" or
            (snapshot.error == "notPresent" and "not_present" or
            (snapshot.warmingUp and "loading" or "unavailable"))
        return { status = status }
    end
    local value = snapshot.value or {}
    local out = { status = "ready", stale = snapshot.stale == true, timestamp = snapshot.timestamp }
    if mode == "cpu" then
        out.percent, out.source = M.percent(value.usagePercent), value.name
    elseif mode == "memory" then
        out.percent = M.ratio(value.usedBytes, value.totalBytes)
        out.used, out.total = value.usedBytes, value.totalBytes
    elseif mode == "gpu" or mode == "vram" then
        local item = M.gpu(value, selected)
        if not item then return { status = selected ~= "" and "device_missing" or "not_present" } end
        out.source, out.deviceId = item.name, item.id
        if mode == "gpu" then
            if item.usageAvailable == true then out.percent = M.percent(item.usagePercent) end
        else
            if M.number(item.dedicatedMemoryBytes) and item.dedicatedMemoryBytes == 0 then
                return { status = "no_vram", source = item.name }
            end
            if item.dedicatedUsageAvailable == true then
                out.percent = M.ratio(item.dedicatedUsedBytes, item.dedicatedMemoryBytes)
                out.used, out.total = item.dedicatedUsedBytes, item.dedicatedMemoryBytes
            end
        end
    elseif mode == "battery" then
        out.percent = M.percent(value.batteryPercent)
        out.charging, out.acPower, out.saver = value.charging, value.acPower, value.saver
    elseif mode == "disk" then
        readVolumes(out,value.volumes or {})
        return out
    elseif mode == "network" then
        out.download, out.upload = value.downloadBytesPerSecond, value.uploadBytesPerSecond
        out.connected = value.connected
        if not M.number(out.download) or not M.number(out.upload) then out.status = "unavailable" end
    elseif mode == "disk_io" then
        out.read, out.write = value.readBytesPerSecond, value.writeBytesPerSecond
        if not M.number(out.read) or not M.number(out.write) then
            out.status = snapshot.warmingUp and "loading" or "unavailable"
        end
    end
    if not M.rateFields[mode] and out.percent == nil then
        out.status = snapshot.warmingUp and "loading" or "unavailable"
    end
    return out
end

local function fresh(snapshot)
    return snapshot and snapshot.available and not snapshot.stale and snapshot.value or nil
end

local function finite(value)
    if type(value) == "number" and value == value and math.abs(value) < math.huge then return value end
end

function M.details(mode, reading, primary, secondary)
    if reading.status ~= "ready" or reading.stale then return nil end
    local base, extra = fresh(primary), fresh(secondary)
    if not base then return nil end

    local info = {}
    if mode == "cpu" and extra then
        info.temperature = finite(extra.temperatureCelsius)
        info.power = M.number(extra.packagePowerWatts) and extra.packagePowerWatts or nil
        info.frequency = M.number(extra.frequencyMHz) and extra.frequencyMHz > 0 and extra.frequencyMHz / 1000 or nil
    elseif mode == "gpu" then
        for _, adapter in ipairs(base.adapters or {}) do
            if adapter.id == reading.deviceId then
                info.temperature = finite(adapter.temperatureCelsius)
                break
            end
        end
        for _, adapter in ipairs(extra and extra.adapters or {}) do
            if adapter.id == reading.deviceId then
                info.power = M.number(adapter.powerWatts) and adapter.powerWatts or nil
                info.frequency = M.number(adapter.frequencyMHz) and adapter.frequencyMHz > 0 and adapter.frequencyMHz / 1000 or nil
                break
            end
        end
    elseif mode == "battery" then
        local rate = finite(base.powerWatts)
        info.power = rate ~= 0 and rate or nil
        info.temperature = finite(base.temperatureCelsius)
        info.remaining = not base.acPower and not base.charging and M.number(base.estimatedRemainingSeconds)
            and base.estimatedRemainingSeconds > 0 and base.estimatedRemainingSeconds or nil
        info.voltage = M.number(base.voltageVolts) and base.voltageVolts or nil
        info.current = finite(base.currentAmps)
        info.capacity = M.number(base.remainingMilliwattHours) and base.remainingMilliwattHours / 1000 or nil
        info.full = M.number(base.fullMilliwattHours) and base.fullMilliwattHours / 1000 or nil
        info.design = M.number(base.designMilliwattHours) and base.designMilliwattHours / 1000 or nil
        info.health = info.full and info.design and info.design > 0 and finite(info.full / info.design * 100) or nil
        info.cycles = M.number(base.cycleCount) and base.cycleCount or nil
    end
    return next(info) and info or nil
end

function M.append(history, now, reading)
    while #history > 0 and history[1].time < now - 60000 do table.remove(history, 1) end
    if reading.status ~= "ready" or reading.stale then return end
    local last = history[#history]
    if last and last.timestamp == reading.timestamp then return end
    history[#history + 1] = { time = now, timestamp = reading.timestamp,
        value = reading.percent, download = reading.download, upload = reading.upload,
        read = reading.read, write = reading.write }
    while #history > 61 do table.remove(history, 1) end
end

function M.mergeHistory(history, now, mode, points)
    if mode=="vram" then
        local available=false
        for _,point in ipairs(points) do available=available or M.number(point.secondary) end
        if not available then return end
    end
    local fields=M.rateFields[mode]
    local byTimestamp={}
    for _,point in ipairs(history) do
        if point.time>=now-60000 then byTimestamp[math.floor(point.timestamp/1000)]=point end
    end
    for _,point in ipairs(points) do
        if M.number(point.timestamp) and M.number(point.ageMs) and point.ageMs<=60000 then
            local entry={time=now-point.ageMs,timestamp=point.timestamp}
            if fields then
                entry[fields[1]]=M.number(point.value) and point.value or nil
                entry[fields[2]]=M.number(point.secondary) and point.secondary or nil
            else
                local reading=point.value
                if mode=="vram" then reading=point.secondary end
                entry.value=M.percent(reading)
            end
            byTimestamp[math.floor(point.timestamp/1000)]=entry
        end
    end
    for i=#history,1,-1 do history[i]=nil end
    for _,point in pairs(byTimestamp) do history[#history+1]=point end
    table.sort(history,function(a,b) return a.timestamp<b.timestamp end)
    while #history>61 do table.remove(history,1) end
end

return M
