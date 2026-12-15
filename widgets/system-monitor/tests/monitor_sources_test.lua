local sources = module.require("modules/monitor_sources.lua")

local function fixture()
    local f = { handles = {}, cards = {}, denied = {},
        created = {}, removed = {} }
    function f.reconcile()
        sources.reconcile(f.handles,
            function(card) return f.cards[card] == true end,
            function(permission) return not f.denied[permission] end,
            function(topic, options)
                f.created[topic] = (f.created[topic] or 0) + 1
                return {
                    options = options,
                    unsubscribe = function()
                        f.removed[topic] = (f.removed[topic] or 0) + 1
                    end,
                }
            end)
    end
    return f
end

return {
    ["GPU and VRAM share one subscription until both cards close"] = function()
        local f = fixture()
        f.cards.gpu, f.cards.vram = true, true
        f.reconcile()
        f.reconcile()
        assert(f.created["system.gpu"] == 1)
        assert(f.handles.gpu.options.whenHidden == "pause")
        assert(f.handles.gpu.options.includeDetails == true)
        assert(not f.handles.gpuTelemetry)
        f.cards.gpu = false
        f.reconcile()
        assert(f.handles.gpu and not f.removed["system.gpu"])
        f.cards.vram = false
        f.reconcile()
        assert(not f.handles.gpu and f.removed["system.gpu"] == 1)
        f.cards.gpu_temperature = true
        f.reconcile()
        assert(f.handles.gpu and f.handles.gpuTelemetry)
        assert(f.handles.gpuTelemetry.options.whenHidden == "pause")
        f.cards.gpu_temperature = false
        f.reconcile()
        f.cards.gpu = true
        f.reconcile()
        assert(f.created["system.gpu"] == 3 and f.removed["system.gpu.telemetry"] == 1)
    end,
    ["hidden cards do not acquire sources and network releases both topics"] = function()
        local f = fixture()
        f.reconcile()
        assert(next(f.handles) == nil and next(f.created) == nil)
        f.cards.network = true
        f.reconcile()
        assert(f.handles.network and f.handles.networkStatus)
        f.cards.network = false
        f.reconcile()
        assert(next(f.handles) == nil)
        assert(f.removed["system.network.traffic"] == 1)
        assert(f.removed["system.network.status"] == 1)
    end,
    ["a disposed subscription set leaves no state in a replacement instance"] = function()
        local first = fixture()
        first.cards.gpu = true
        first.reconcile()
        for _, handle in pairs(first.handles) do handle:unsubscribe() end
        first.handles = {}
        first.reconcile()
        assert(first.created["system.gpu"] == 2)
        assert(first.removed["system.gpu"] == 1)
        assert(first.handles.gpu.options.includeDetails == true)
        local replacement = fixture()
        replacement.cards.gpu = true
        replacement.reconcile()
        assert(replacement.created["system.gpu"] == 1)
        assert(replacement.handles.gpu.options.includeDetails == true)
        first.reconcile()
        assert(first.created["system.gpu"] == 2)
    end,
    ["permission changes reconcile active sources"] = function()
        local f = fixture()
        f.cards.disk_io = true
        f.reconcile()
        assert(f.handles.diskIo)
        f.denied["system.storage.read"] = true
        f.reconcile()
        assert(not f.handles.diskIo)
        f.denied["system.storage.read"] = false
        f.reconcile()
        assert(f.created["system.storage.io"] == 2)
    end,
    ["unset card values respect defaults and persisted false values"] = function()
        assert(sources.cardShown("cpu", nil))
        assert(not sources.cardShown("disk_io", nil))
        assert(not sources.cardShown("uptime", nil))
        assert(not sources.cardShown("cpu", false))
        assert(not sources.cardShown("cpu", "false"))
        assert(not sources.cardShown("cpu", "0"))
        assert(sources.cardShown("disk_io", true))
    end,
}
