local carousel = module.require("modules/carousel.lua")
local artwork = module.require("modules/artwork.lua")
local cardStyle = module.require("modules/card_style.lua")

local FRAME = "carousel.slide"
local LAUNCH_FRAME = "carousel.launch"
local HOVER_FRAME = "carousel.hover"
local LAUNCH_MS = 340
local HOVER_MS = 110
local centerInk = {x="center",y="center"}
local chooseCoverIcon = utf8.char(0xE71A) -- image_add_20_regular
local clearCoverIcon = utf8.char(0xF19F) -- arrow_reset_20_regular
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
    if model.hovered and not model.byId[model.hovered] then model.hovered = nil end
    artwork.refreshItems(model.covers)
end

local function region(card, item)
    interaction.region({
        key="game."..item.id,
        shape={type="roundedRect",x=card.x,y=card.y,width=card.w,height=card.h,radius=card.radius},
        cursor="hand", tooltip=item.title, focusable=true,
        events={click={id="cover.select",value=item.id},doubleClick={id="cover.launch",value=item.id},
            wheel={id="carousel.wheel"},contextMenu={id="cover.menu",value=item.id},
            pointerEnter={id="cover.hover",value=item.id},pointerLeave={id="cover.leave",value=item.id}},
        accessibility={role="button",label=item.title},
    })
end

local function render(_, model)
    syncCollection(model)
    local w,h = layout.width(),layout.height()
    if w < 4 or h < 4 then return end
    if not model.preview then
        interaction.region({
            key="collection.open", shape={type="rect",x=0,y=0,width=w,height=h},
            events={click={id="collection.open"},wheel={id="carousel.wheel"}},
            accessibility={role="button",label=l10n.tr("lua_widget.game_cover_carousel.open")},
        })
    end
    local count = #model.items
    if count == 0 then
        artwork.visible(model.covers,nil)
        if model.revision then
            local fg = widget.theme().contentTheme == 1 and 0x233247 or 0xF5F8FF
            draw.text(w/2,h/2,l10n.tr("lua_widget.game_cover_carousel.empty"),math.min(14,h/4),
                fg,w*0.89,true,true,nil,1,nil,centerInk)
        end
        return
    end
    local preference = storage.get("coverFormat")
    if preference ~= "portrait" and preference ~= "landscape" then preference = "auto" end
    local geometry = carousel.layout(w,h,preference,storage.get("arrangement"))
    local images, pending = {}, {}
    if not model.preview then artwork.readPermissions(model.covers) end
    local cards = carousel.cards(geometry,model.position,count,function(index)
        local item = model.items[index]
        if model.preview then
            images[index] = samples[geometry.format][item.id]
        else
            images[index],pending[index] = artwork.image(model.covers,item,geometry.format)
        end
        return images[index]
    end,function(index)
        local id = model.items[index].id
        local active = model.hovered == id
        if model.hoverLevels then return model.hoverLevels[id] or 0,active end
        return active and 1 or 0,active
    end)
    if not model.preview then
        local firstMissing
        for i=#cards,1,-1 do
            firstMissing = pending[cards[i].index]
            if firstMissing then break end
        end
        artwork.visible(model.covers,firstMissing)
    end
    for _,card in ipairs(cards) do
        local item = model.items[card.index]
        local launch = model.launch
        local progress = launch and launch.item == item.id and launch.elapsed/LAUNCH_MS or nil
        cardStyle.paint(card,item,images[card.index],progress)
        if not model.preview then region(card,item) end
    end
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

local function hover(model, item, entered)
    local previous = model.hovered
    if entered then
        if previous == item then return end
        model.hovered = item
    else
        if previous ~= item then return end
        model.hovered = nil
    end
    if animation.requestFrame(HOVER_FRAME) then
        if not model.hoverLevels then
            model.hoverLevels = previous and {[previous]=1} or {}
        end
    else
        model.hoverLevels = nil
    end
    widget.invalidate()
end

local function animateHover(model, event)
    local levels = model.hoverLevels
    if not levels then return end
    local target = model.hovered
    local step = (event.deltaMs or 0)/HOVER_MS
    local pending = false
    for item,value in pairs(levels) do
        if item ~= target then
            local faded = math.max(0,value-step)
            levels[item] = faded > 0 and faded or nil
            pending = pending or faded > 0
        end
    end
    if target then
        levels[target] = math.min(1,(levels[target] or 0)+step)
        pending = pending or levels[target] < 1
    end
    if not pending or not animation.requestFrame(HOVER_FRAME) then
        model.hoverLevels = nil
    end
    widget.invalidate()
end

local function action(model, event)
    local id = event.id
    if id == "carousel.wheel" then
        move(model,event.delta or 0)
    elseif id == "collection.open" then
        model.clicked = nil
        widget.openCollection()
    else
        local item = model.byId and model.byId[event.value]
        if not item then return end
        if id == "cover.choose" then
            artwork.choose(model.covers,item.id)
        elseif id == "cover.clear" then
            artwork.clear(model.covers,item.id)
        elseif id == "cover.hover" or id == "cover.leave" then
            hover(model,item.id,id == "cover.hover")
        elseif (id == "cover.launch" and model.clicked == item.id or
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
        animateHover(model,e)
    elseif e.kind == "schedule" then
        artwork.onSchedule(model.covers,e.id)
    elseif e.kind == "task.complete" then
        if model.launch and e.taskId == model.launch.request and not e.ok then
            model.launch = nil
            animation.cancelFrame(LAUNCH_FRAME)
            widget.invalidate()
        end
        artwork.complete(model.covers,e)
    elseif e.kind == "settings.changed" then
        widget.invalidate()
    elseif e.kind == "visibility" and not e.visible then
        snap(model)
        animation.cancelFrame(FRAME)
        model.launch = nil
        animation.cancelFrame(LAUNCH_FRAME)
        model.hovered,model.hoverLevels = nil,nil
        animation.cancelFrame(HOVER_FRAME)
    end
end

local function menu(_, model, request)
    if not request or request.id ~= "cover.menu" or not model.byId or not model.byId[request.value] then return end
    local id = request.value
    local entries = {{id="cover.choose",value=id,label=l10n.tr("lua_widget.game_cover_carousel.choose"),
        icon=chooseCoverIcon,iconFont="fluent-regular",enabled=widget.hasPermission("filesystem.userSelected.read")}}
    if model.covers.handles[id] then
        entries[#entries+1] = {id="cover.clear",value=id,label=l10n.tr("lua_widget.game_cover_carousel.clear"),
            icon=clearCoverIcon,iconFont="fluent-regular"}
    end
    return ui.menu(entries)
end

return widget.define({
    name=l10n.tr("lua_widget.game_cover_carousel.name"),
    useCustomStyle=true, lockAppearance=true, followPersonalizationDefault=false, showTitle=false,
    bg=0, border=0, alpha=0, borderAlpha=0, gradientEndA=0,
    edgeHighlightEnabled=false, glassEnabled=false, acrylicEnabled=false,
    settings={fields={{
        key="coverFormat",type="select",label=l10n.tr("lua_widget.game_cover_carousel.format"),
        options={"auto","landscape","portrait"},default="auto",
        optionLabels={l10n.tr("lua_widget.game_cover_carousel.auto"),
            l10n.tr("lua_widget.game_cover_carousel.landscape"),l10n.tr("lua_widget.game_cover_carousel.portrait")},
        agentDescription="Chooses the platform artwork orientation and the shape of cards without artwork. Auto requests portrait covers in wide or square widgets and landscape covers in tall widgets. A chosen local image takes priority. Cards use a common base height when scrolling sideways and a common base width when scrolling vertically. The other side follows the artwork aspect ratio within the widget's space limits. Stacked cards scale with depth. Very long or narrow images stay whole inside the available card.",
    },{
        key="arrangement",type="select",label=l10n.tr("lua_widget.game_cover_carousel.arrangement"),
        options={"center","leading","trailing","flat"},default="center",
        optionLabels={l10n.tr("lua_widget.game_cover_carousel.arrangement_center"),
            l10n.tr("lua_widget.game_cover_carousel.arrangement_leading"),
            l10n.tr("lua_widget.game_cover_carousel.arrangement_trailing"),
            l10n.tr("lua_widget.game_cover_carousel.arrangement_flat")},
        agentDescription="Controls spacing and how size changes are aligned. Centered stack overlaps cards and centers their height or width. Top or left aligned stack keeps the top edge fixed when scrolling sideways and the left edge fixed when scrolling vertically. Bottom or right aligned stack fixes the opposite edge. In every stack, hovering brings the card forward without scrolling it to the center. Flat lays out separate cards and enlarges a hovered card in its reserved space. The default is the centered stack.",
    }}},
    setup=setup,render=render,event=event,menu=menu,
})
