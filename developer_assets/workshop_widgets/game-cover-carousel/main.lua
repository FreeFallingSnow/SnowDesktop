local carousel = module.require("modules/carousel.lua")
local artwork = module.require("modules/artwork.lua")
local cardStyle = module.require("modules/card_style.lua")
local preferences = module.require("modules/preferences.lua")
local online = module.require("modules/steamgriddb.lua")

local FRAME = "carousel.slide"
local LAUNCH_FRAME = "carousel.launch"
local HOVER_FRAME = "carousel.hover"
local LAUNCH_MS = 340
local HOVER_MS = 130
local centerInk = {x="center",y="center"}
local chooseCoverIcon = utf8.char(0xE71A) -- image_add_20_regular
local clearCoverIcon = utf8.char(0xF19F) -- arrow_reset_20_regular
local searchCoverIcon = utf8.char(0xF68F) -- search_20_regular
local coverMenu = {
    {format="landscape",choose=l10n.tr("lua_widget.game_cover_carousel.choose_landscape"),
        clear=l10n.tr("lua_widget.game_cover_carousel.clear_landscape")},
    {format="portrait",choose=l10n.tr("lua_widget.game_cover_carousel.choose_portrait"),
        clear=l10n.tr("lua_widget.game_cover_carousel.clear_portrait")},
}
local previewItems = {
    {id="harbor",title=l10n.tr("lua_widget.game_cover_carousel.preview_harbor"),sample=true},
    {id="dune",title=l10n.tr("lua_widget.game_cover_carousel.preview_dune"),sample=true},
    {id="ocean",title=l10n.tr("lua_widget.game_cover_carousel.preview_ocean"),sample=true},
    {id="chess",title=l10n.tr("lua_widget.game_cover_carousel.preview_chess"),sample=true},
    {id="racing",title=l10n.tr("lua_widget.game_cover_carousel.preview_racing")},
}
local samples = {portrait={},landscape={}}
for _,item in ipairs(previewItems) do
    if item.sample then
        samples.portrait[item.id] = {
            handle=resource.image("preview-"..item.id.."-portrait"),width=240,height=360,
        }
        samples.landscape[item.id] = {
            handle=resource.image("preview-"..item.id.."-landscape"),width=320,height=180,
        }
    end
end

local function setup(context)
    return {items=context.preview and previewItems or {}, preview=context.preview,
        covers=artwork.setup(), position=0, target=0}
end

local function syncCollection(model)
    if model.preview then return end
    local revision, items = widget.collectionItems(model.revision)
    if revision == model.revision and not items then return end
    local index = carousel.nearest(model.position,#model.items)
    local previous = index and model.items[index].id
    model.items, model.byId = items or {}, {}
    model.revision, model.clicked = revision, nil
    model.position, model.target = 0, 0
    for i,item in ipairs(model.items) do
        model.byId[item.id] = item
        if item.id == previous then model.position,model.target = i-1,i-1 end
    end
    model.hitCards,model.hitLayout,model.focusTransition = nil,nil,nil
    if model.pointer and model.pointer.item and not model.byId[model.pointer.item] then
        model.pointer.item = nil
    end
    artwork.refreshItems(model.covers)
end

local function cardKey(card,item)
    return (card.wrapSide and "game.wrap."..card.wrapSide.."." or "game.item.")..item.id
end

local function region(card, item)
    interaction.region({
        key=cardKey(card,item),
        shape={type="roundedRect",x=card.x,y=card.y,width=card.w,height=card.h,radius=card.radius},
        cursor="hand", tooltip=item.title, focusable=true,
        events={click={id="cover.select",value=item.id},doubleClick={id="cover.launch",value=item.id},
            wheel={id="carousel.wheel"},contextMenu={id="cover.menu",value=item.id,scope="component"},
            pointerEnter={id="carousel.pointer",value=item.id},pointerLeave={id="carousel.leave"}},
        accessibility={role="button",label=item.title},
    })
end

local function pointerAxis(geometry, pointer)
    if not pointer then return end
    if geometry.horizontal then return pointer.x and pointer.x-geometry.cx end
    return pointer.y and pointer.y-geometry.cy
end

local function pointerState(model, event)
    if not event then return nil,nil end
    local item = event.value
    if event.targetKey and not item and model.hitCards then
        for _,card in ipairs(model.hitCards) do
            local candidate = model.items[card.index]
            if cardKey(card,candidate)==event.targetKey then item=candidate.id;break end
        end
    end
    local pointer = {item=item,x=event.x,y=event.y}
    if not item and model.hitLayout then
        local nearest = carousel.closest(model.hitCards,pointerAxis(model.hitLayout,pointer))
        item = nearest and model.items[nearest.index].id
        pointer.nearest,pointer.position = item,model.position
    end
    return pointer,item
end

local function resolveFocus(model, index, offset, strength, side, elapsed)
    local item = index and model.items[index].id
    if item ~= model.focusedItem or strength ~= model.targetStrength or side ~= model.focusedSide then
        model.focusedItem,model.targetStrength,model.focusedSide = item,strength,side
        if strength > 0 and model.hitCards and ((model.preview and elapsed ~= nil) or
                (not model.preview and animation.requestFrame(HOVER_FRAME))) then
            local snapshot = {}
            for _,card in ipairs(model.hitCards) do snapshot[card.visualKey] = card end
            model.focusTransition = {snapshot=snapshot,started=time.monotonic()-(elapsed or 0)}
        else
            model.focusTransition = nil
            if not model.preview then animation.cancelFrame(HOVER_FRAME) end
        end
    end
    local transition = model.focusTransition
    if not transition then return offset,strength end
    local t = math.min(1,(time.monotonic()-transition.started)/HOVER_MS)
    return offset,strength,transition.snapshot,1-(1-t)^3,math.min(1,t*8)
end

local function galleryLayout(w,h,count)
    local preference = storage.get("coverFormat")
    if preference ~= "portrait" and preference ~= "landscape" then preference = "auto" end
    local uniformSize = storage.get("uniformCardSize") == "1"
    return carousel.layout(w,h,{
        format=preference,mode=storage.get("layoutMode"),count=count,
        horizontal=storage.get("horizontalAlignment"),vertical=storage.get("verticalAlignment"),
        scale=tonumber(storage.get("coverScale")),fadeEdges=true,uniformSize=uniformSize,
    }),uniformSize
end

local function render(context, model)
    syncCollection(model)
    local w,h = layout.width(),layout.height()
    if w < 4 or h < 4 then return end
    local viewport={type="rect",x=0,y=0,width=w,height=h}
    interaction.region({
        key="collection.open", shape=viewport,
        events={click={id="collection.open"},wheel={id="carousel.wheel"},
            pointerEnter={id="carousel.pointer"},pointerLeave={id="carousel.leave"},
            contextMenu={id="carousel.menu",scope="component"},
            pointerMove={id="carousel.pointer"}},
        accessibility={role="button",label=l10n.tr("lua_widget.game_cover_carousel.open")},
    })
    local count = #model.items
    if count == 0 then
        model.focusedItem,model.focusTransition = nil,nil
        model.targetStrength,model.focusedSide = nil,nil
        model.hitLayout,model.hitCards = nil,nil
        artwork.visible(model.covers,nil)
        if model.revision then
            local fg = widget.theme().contentTheme == 1 and 0x233247 or 0xF5F8FF
            draw.text(w/2,h/2,l10n.tr("lua_widget.game_cover_carousel.empty"),math.min(14,h/4),
                fg,w*0.89,true,true,nil,1,nil,centerInk)
        end
        return
    end
    local geometry,uniformSize = galleryLayout(w,h,count)
    local images, pending = {}, {}
    if not model.preview then artwork.readPermissions(model.covers) end
    local pointer = model.pointer
    if context.previewPointer then pointer = pointerState(model,context.previewPointer) end
    local match = pointer and (pointer.item or pointer.position == model.position and pointer.nearest)
    local focus = {
        matches=match and function(index) return model.items[index].id == match end,
        axis=pointerAxis(geometry,pointer),
        defaultHover=storage.get("defaultHover") == "1",
        resolve=function(index,offset,amount,side)
            return resolveFocus(model,index,offset,amount,side,context.previewElapsedMs)
        end,
    }
    local function imageAt(index)
        local item = model.items[index]
        if model.preview then
            images[index] = samples[geometry.format][item.id]
        else
            images[index],pending[index] = artwork.image(model.covers,item,geometry.format)
        end
        return images[index]
    end
    local cards,_,fade = carousel.cards(geometry,model.position,count,imageAt,focus)
    model.hitLayout,model.hitCards = geometry,cards
    if not model.preview then
        local firstMissing
        for i=#cards,1,-1 do
            firstMissing = pending[cards[i].index]
            if firstMissing then break end
        end
        artwork.visible(model.covers,firstMissing)
    end
    local clip = fade or {}
    clip.interaction = true
    draw.pushClip(0,0,w,h,clip)
    local imageFit = uniformSize and "cover" or "contain"
    for _,card in ipairs(cards) do
        local item = model.items[card.index]
        local launch = model.launch
        local progress = launch and launch.item == item.id and launch.elapsed/LAUNCH_MS or nil
        cardStyle.paint(card,item,images[card.index],progress,imageFit)
        region(card,item)
    end
    draw.popClip()
end

local function snap(model)
    local count = #model.items
    local nearest = carousel.nearest(model.target,count)
    model.position,model.target = nearest and nearest-1 or 0,nearest and nearest-1 or 0
end

local function move(model, delta)
    local count = #model.items
    if count < 2 or delta == 0 then return end
    model.target = model.target-delta/120
    if count == 2 then model.target = math.max(0,math.min(1,model.target)) end
    model.lastWheel = time.monotonic()
    if not animation.requestFrame(FRAME) then snap(model) end
    widget.invalidate()
end

local function advance(model, event)
    local settled = time.monotonic()-(model.lastWheel or 0) >= 110
    if settled then model.target = math.floor(model.target+0.5) end
    local remaining = model.target-model.position
    if settled and math.abs(remaining) < 0.003 then
        snap(model)
    else
        model.position = model.position+remaining*(1-math.exp(-math.min(50,event.deltaMs or 0)/34))
        if not animation.requestFrame(FRAME) then snap(model) end
    end
    widget.invalidate()
end

local function animateLaunch(model, event)
    local launch = model.launch
    if not launch then return end
    launch.elapsed = launch.elapsed+(event.deltaMs or 0)
    if launch.elapsed >= LAUNCH_MS or not animation.requestFrame(LAUNCH_FRAME) then
        model.launch = nil
    end
    widget.invalidate()
end

local function pointerChanged(model, event)
    local item
    model.pointer,item = pointerState(model,event)
    if model.focusedItem ~= item then widget.invalidate() end
end

local function animateHover(model)
    local transition = model.focusTransition
    if not transition then return end
    if time.monotonic()-transition.started >= HOVER_MS or not animation.requestFrame(HOVER_FRAME) then
        model.focusTransition = nil
    end
    widget.invalidate()
end

local function menuItem(model, id)
    if id ~= nil then return model.byId and model.byId[id] end
    local index = carousel.nearest(model.position,#model.items)
    return index and model.items[index]
end

local function surfaceOptions(ctx,model,surface,variant,payload)
    if surface ~= "panel" or variant ~= nil then return nil end
    if ctx.surface ~= "desktop" and ctx.surface ~= "preview" then return nil end
    local item = payload or menuItem(model)
    if not item then return nil end
    local geometry = model.hitLayout or galleryLayout(layout.width(),layout.height(),#model.items)
    local state,options = online.prepare(item,geometry.format)
    if ctx.preview then model.online = state
    else model.pendingOnline = state end
    return options
end

local function action(model, event)
    local id = event.id
    local edit,format
    if event.source == "contextMenu" then
        edit,format = id:match("^cover%.(%a+)%.(%a+)$")
    end
    if id == "carousel.wheel" then
        move(model,event.delta or 0)
    elseif id == "collection.open" then
        model.clicked = nil
        widget.openCollection()
    elseif id == "carousel.pointer" or id == "carousel.leave" then
        pointerChanged(model,id == "carousel.pointer" and event or nil)
    elseif id == "cover.search" or (edit == "choose" or edit == "clear") and
            (format == "portrait" or format == "landscape") then
        local item = menuItem(model,event.value)
        if not item then return end
        if id == "cover.search" then
            widget.openSurface("panel",nil,item)
        elseif edit == "choose" then
            artwork.choose(model.covers,item.id,format)
        elseif edit == "clear" then
            artwork.clear(model.covers,item.id,format)
        end
    elseif type(id) == "string" and id:sub(1,7) == "online." then
        online.action(model.online,event)
    elseif event.source == "contextMenu" and preferences.applyMenu(id) then
        widget.invalidate()
    else
        local item = model.byId and model.byId[event.value]
        if not item then return end
        if (id == "cover.launch" and model.clicked == item.id or
                id == "cover.select" and event.source == "keyboard") and item.availability == "available" then
            local request = task.start("shell.openItem",{ref=item.reference})
            if request and animation.requestFrame(LAUNCH_FRAME) then
                model.launch = {request=request,item=item.id,elapsed=0}
                widget.invalidate()
            end
        elseif id == "cover.select" then
            model.clicked = item.id
        end
    end
end

local function event(_, model, e)
    if e.kind == "action" then
        action(model,e)
    elseif e.kind == "frame" and e.id == FRAME then
        advance(model,e)
    elseif e.kind == "frame" and e.id == LAUNCH_FRAME then
        animateLaunch(model,e)
    elseif e.kind == "frame" and e.id == HOVER_FRAME then
        animateHover(model)
    elseif e.kind == "schedule" then
        online.onSchedule(model.online,e.id)
        artwork.onSchedule(model.covers,e.id)
    elseif e.kind == "task.complete" then
        if model.launch and e.taskId == model.launch.request and not e.ok then
            model.launch = nil
            animation.cancelFrame(LAUNCH_FRAME)
            widget.invalidate()
        end
        online.complete(model.online,e,function(id,format,path,value)
            syncCollection(model)
            return model.byId and model.byId[id] and artwork.useOnline(model.covers,id,format,path,value)
        end)
        artwork.complete(model.covers,e)
    elseif e.kind == "panel" and e.action == "opened" and model.pendingOnline then
        -- A queued replacement can close the old panel after resolving the next one.
        online.cancel(model.online)
        model.online,model.pendingOnline = model.pendingOnline,nil
        online.search(model.online)
        widget.invalidate()
    elseif e.kind == "panel" and e.action == "closed" then
        online.cancel(model.online)
        model.online = nil
        widget.invalidate()
    elseif e.kind == "settings.changed" then
        if model.online then
            for _,key in ipairs(e.keys or {}) do
                if key == online.settings.key then
                    online.cancel(model.online)
                    widget.closePanel()
                    model.online = nil
                    break
                end
            end
        end
        widget.invalidate()
    elseif e.kind == "visibility" and not e.visible then
        snap(model)
        animation.cancelFrame(FRAME)
        model.launch = nil
        animation.cancelFrame(LAUNCH_FRAME)
        model.pointer,model.focusedItem,model.focusTransition = nil,nil,nil
        model.targetStrength,model.focusedSide = nil,nil
        model.hitLayout,model.hitCards = nil,nil
        animation.cancelFrame(HOVER_FRAME)
    end
end

local function menu(_, model, request)
    if not request or request.id ~= "cover.menu" and request.id ~= "carousel.menu" then return end
    local entries = {}
    local item = menuItem(model,request.value)
    if item then
        entries[#entries+1] = {id="cover.search",label=l10n.tr("lua_widget.game_cover_carousel.online_search"),
            icon=searchCoverIcon,iconFont="fluent-regular"}
        local canChoose = widget.hasPermission("filesystem.userSelected.read")
        for _,entry in ipairs(coverMenu) do
            entries[#entries+1] = {id="cover.choose."..entry.format,label=entry.choose,
                icon=chooseCoverIcon,iconFont="fluent-regular",enabled=canChoose}
        end
        for _,entry in ipairs(coverMenu) do
            if artwork.hasCustom(model.covers,item.id,entry.format) then
                entries[#entries+1] = {id="cover.clear."..entry.format,label=entry.clear,
                    icon=clearCoverIcon,iconFont="fluent-regular"}
            end
        end
        entries[#entries+1] = {type="separator"}
    end
    preferences.appendMenu(entries)
    return ui.menu(entries)
end

local fields = {table.unpack(preferences.fields)}
fields[#fields+1] = online.settings

return widget.define({
    name=l10n.tr("lua_widget.game_cover_carousel.name"),
    useCustomStyle=true, lockAppearance=true, followPersonalizationDefault=false, showTitle=false,
    bg=0, border=0, alpha=0, borderAlpha=0, gradientEndA=0,
    edgeHighlightEnabled=false, glassEnabled=false, acrylicEnabled=false,
    settings={fields=fields},
    migrateStorage=function(oldVersion)
        preferences.migrate(oldVersion)
        artwork.migrate(oldVersion)
    end,
    setup=setup,render=render,event=event,menu=menu,surfaceOptions=surfaceOptions,
    panel=function(_,model) return online.panel(model.online or model.pendingOnline) end,
})
