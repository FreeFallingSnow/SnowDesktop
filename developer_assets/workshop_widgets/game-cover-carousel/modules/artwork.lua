local artwork = {}
local LOAD = "covers.load"
local PERMISSION = "filesystem.userSelected.read"
local ONLINE = "steamgriddb:"
local EXTENSIONS = {"jpg","jpeg","png","webp","bmp","gif","tif","tiff"}

function artwork.migrate(oldVersion)
    if oldVersion >= 5 then return end
    local saved = storage.get("covers")
    if type(saved) ~= "table" then return end
    for item,handle in pairs(saved) do
        if type(handle) == "string" then saved[item] = {legacy=handle} end
    end
    storage.set("covers",saved)
end

function artwork.setup()
    local saved = storage.get("covers")
    return {handles=type(saved)=="table" and saved or {}, images={}, failures={}, retired={},
        automatic={portrait={},landscape={}}, canFetch=widget.hasFeature("task.game.artwork.fromItem"),
        canLoadOnline=widget.hasFeature("task.game.artwork.steamGridDb")}
end

function artwork.refreshItems(state)
    state.automatic = {portrait={},landscape={}}
end

function artwork.readPermissions(state)
    state.readable = widget.hasPermission(PERMISSION)
    state.network = widget.hasPermission("network.internet")
    state.fetchable = state.canFetch and state.network
end

local function onlinePath(handle)
    if type(handle) == "string" and handle:sub(1,#ONLINE) == ONLINE then
        return handle:sub(#ONLINE+1)
    end
end

local function retire(state, handle)
    if not handle or onlinePath(handle) then return end
    state.retired[handle] = true
end

local function releaseNext(state)
    if state.releasing then return end
    for handle in pairs(state.retired) do
        if not state.load or state.load.handle ~= handle then
            local request = task.start("filesystem.release",{handle=handle})
            if request then state.releasing = {request=request,handle=handle} end
            return
        end
    end
end

local function storeCovers(state, item, covers)
    local previous = state.handles[item]
    state.handles[item] = next(covers) and covers or nil
    local saved = pcall(storage.set,"covers",state.handles)
    if not saved then
        state.handles[item] = previous
        return false
    end
    for _,handle in pairs(previous or {}) do
        if handle and handle ~= covers.portrait and handle ~= covers.landscape and handle ~= covers.legacy then
            state.images[handle],state.failures[handle] = nil,nil
            retire(state,handle)
        end
    end
    return true
end

local function storeCover(state, item, format, handle)
    local previous = state.handles[item] or {}
    local covers = {portrait=previous.portrait,landscape=previous.landscape,legacy=previous.legacy}
    -- An explicit removal takes precedence over an old cover that has yet to be classified.
    if not handle and covers.legacy then handle = false end
    covers[format] = handle
    if covers.portrait ~= nil and covers.landscape ~= nil then
        covers.legacy = nil
        covers.portrait,covers.landscape = covers.portrait or nil,covers.landscape or nil
    end
    return storeCovers(state,item,covers)
end

function artwork.hasCustom(state, item, format)
    local covers = state.handles[item]
    return covers and type(covers[format]) == "string"
end

function artwork.choose(state, item, format)
    if state.choice or not widget.hasPermission(PERMISSION) then return end
    local request = task.start("filesystem.pickOpen",{extensions=EXTENSIONS})
    if request then state.choice = {request=request,item=item,format=format} end
end

function artwork.clear(state, item, format)
    if not artwork.hasCustom(state,item,format) or state.choice then return end
    if storeCover(state,item,format,nil) then widget.invalidate() end
    releaseNext(state)
end

local function decoded(value)
    return {handle=value.image, width=value.width, height=value.height}
end

function artwork.useOnline(state, item, format, path, value)
    local handle = ONLINE..path
    if not storeCover(state,item,format,handle) then return false end
    state.images[handle],state.failures[handle] = decoded(value),nil
    releaseNext(state)
    widget.invalidate()
    return true
end

function artwork.image(state, item, format)
    local id = item.id
    local covers = state.handles[id]
    local slot = covers and (covers[format] ~= nil and format or "legacy")
    local handle = covers and covers[slot]
    local asset = onlinePath(handle)
    local usable = asset and state.canLoadOnline and state.network or not asset and state.readable
    if usable and handle and not state.failures[handle] then
        local image = state.images[handle]
        if image and resource.status(image.handle).state ~= "error" then
            local naturalFormat = image.width >= image.height and "landscape" or "portrait"
            if slot ~= "legacy" or naturalFormat == format then return image end
        else
            state.images[handle] = nil
            return nil,{item=id,handle=handle,asset=asset,slot=slot}
        end
    end
    if not state.fetchable or item.availability ~= "available" then return end
    local cache = state.automatic[format]
    local value = cache[id]
    if value == false then return end
    if value and resource.status(value.handle).state ~= "error" then return value end
    cache[id] = nil
    return nil,{item=id,ref=item.reference,format=format,cache=cache}
end

function artwork.visible(state, firstMissing)
    state.nextItem = firstMissing
    if firstMissing and not state.load and not state.scheduled then
        state.scheduled = schedule.after(LOAD,1)
    end
end

function artwork.onSchedule(state, id)
    if id ~= LOAD then return end
    state.scheduled = false
    local nextItem = state.nextItem
    if state.load or not nextItem then return end
    local request
    if nextItem.handle then
        local covers = state.handles[nextItem.item]
        if not covers or covers[nextItem.slot] ~= nextItem.handle then return end
        if nextItem.asset then
            if not widget.hasPermission("network.internet") then return end
            request = task.start("game.artwork",{provider="steamgriddb",asset=nextItem.asset,maxDimension=640})
        else
            if not widget.hasPermission(PERMISSION) then return end
            request = task.start("filesystem.image",{handle=nextItem.handle,maxDimension=640})
        end
    else
        if state.automatic[nextItem.format] ~= nextItem.cache or not widget.hasPermission("network.internet") then return end
        request = task.start("game.artwork",{ref=nextItem.ref,format=nextItem.format,maxDimension=640})
    end
    if request then
        nextItem.request = request
        state.load = nextItem
    else
        if nextItem.cache then nextItem.cache[nextItem.item] = false
        else state.failures[nextItem.handle] = true end
        widget.invalidate()
    end
end

function artwork.complete(state, event)
    local choice = state.choice
    local load = state.load
    local release = state.releasing
    if choice and choice.request == event.taskId then
        state.choice = nil
        if choice.handle then
            if event.ok and event.value.image and storeCover(state,choice.item,choice.format,choice.handle) then
                state.images[choice.handle] = decoded(event.value)
                widget.invalidate()
            else
                retire(state,choice.handle)
            end
        elseif event.ok and event.value.handle then
            local handle = event.value.handle
            local request = task.start("filesystem.image",{handle=handle,maxDimension=640})
            if request then
                choice.request,choice.handle = request,handle
                state.choice = choice
            else
                retire(state,handle)
            end
        end
    elseif load and load.request == event.taskId then
        state.load = nil
        if load.cache then
            if event.ok and event.value.image then
                load.cache[load.item] = decoded(event.value)
            elseif event.error ~= "permissionDenied" and event.error ~= "permissionRevoked"
                and event.error ~= "canceled" then
                load.cache[load.item] = false
            end
        else
            local covers = state.handles[load.item]
            if covers and covers[load.slot] == load.handle then
                if event.ok and event.value.image then
                    state.images[load.handle] = decoded(event.value)
                    if load.slot == "legacy" then
                        local format = event.value.width >= event.value.height and "landscape" or "portrait"
                        local migrated = {portrait=covers.portrait,landscape=covers.landscape}
                        if migrated[format] == nil then migrated[format] = load.handle end
                        migrated.portrait,migrated.landscape = migrated.portrait or nil,migrated.landscape or nil
                        storeCovers(state,load.item,migrated)
                    end
                elseif event.error ~= "permissionDenied" and event.error ~= "permissionRevoked"
                    and event.error ~= "canceled" then
                    state.failures[load.handle] = true
                end
            end
        end
        widget.invalidate()
    elseif release and release.request == event.taskId then
        state.releasing = nil
        if event.error == "handleBusy" then return end
        state.retired[release.handle] = nil
    else
        return
    end
    releaseNext(state)
end

return artwork
