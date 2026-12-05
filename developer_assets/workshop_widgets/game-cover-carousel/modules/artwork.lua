local artwork = {}
local LOAD = "covers.load"
local PERMISSION = "filesystem.userSelected.read"
local ONLINE = "steamgriddb:"
local EXTENSIONS = {"jpg","jpeg","png","webp","bmp","gif","tif","tiff"}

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

local function storeCover(state, item, handle)
    local previous = state.handles[item]
    state.handles[item] = handle
    local saved = pcall(storage.set,"covers",state.handles)
    if not saved then
        state.handles[item] = previous
        return false
    end
    state.images[item], state.failures[item] = nil, nil
    if previous ~= handle then retire(state,previous) end
    return true
end

function artwork.choose(state, item)
    if state.choice or not widget.hasPermission(PERMISSION) then return end
    local request = task.start("filesystem.pickOpen",{extensions=EXTENSIONS})
    if request then state.choice = {request=request,item=item} end
end

function artwork.clear(state, item)
    if not state.handles[item] or state.choice then return end
    if storeCover(state,item,nil) then widget.invalidate() end
    releaseNext(state)
end

local function decoded(value)
    return {handle=value.image, width=value.width, height=value.height}
end

function artwork.useOnline(state, item, path, value)
    if not storeCover(state,item,ONLINE..path) then return false end
    state.images[item] = decoded(value)
    releaseNext(state)
    widget.invalidate()
    return true
end

function artwork.image(state, item, format)
    local id = item.id
    local handle = state.handles[id]
    local asset = onlinePath(handle)
    local usable = asset and state.canLoadOnline and state.network or not asset and state.readable
    if usable and handle and state.failures[id] ~= handle then
        local image = state.images[id]
        if image and resource.status(image.handle).state ~= "error" then return image end
        state.images[id] = nil
        return nil,{item=id,handle=handle,asset=asset}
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
        if state.handles[nextItem.item] ~= nextItem.handle then return end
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
        else state.failures[nextItem.item] = nextItem.handle end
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
            if event.ok and event.value.image and storeCover(state,choice.item,choice.handle) then
                state.images[choice.item] = decoded(event.value)
                widget.invalidate()
            else
                retire(state,choice.handle)
            end
        elseif event.ok and event.value.handle then
            local handle = event.value.handle
            local request = task.start("filesystem.image",{handle=handle,maxDimension=640})
            if request then
                state.choice = {request=request,item=choice.item,handle=handle}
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
        elseif state.handles[load.item] == load.handle then
            if event.ok and event.value.image then
                state.images[load.item] = decoded(event.value)
            elseif event.error ~= "permissionDenied" and event.error ~= "permissionRevoked" then
                state.failures[load.item] = load.handle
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
