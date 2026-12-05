local carousel = module.require("modules/carousel.lua")
local artwork = module.require("modules/artwork.lua")

local FRAME = "carousel.slide"
local centerInk = {x="center",y="center"}
local palettes = {
    {0x7188AA,0x203451}, {0xAA765F,0x482E49}, {0x619789,0x204855},
    {0x8C779F,0x37324B}, {0x668FB5,0x1D2B50},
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
        samples.portrait[item.id] = resource.image("preview-"..item.id.."-portrait")
        samples.landscape[item.id] = resource.image("preview-"..item.id.."-landscape")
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
    artwork.refreshItems(model.covers)
end

local function palette(item)
    local hash = 0
    for i=1,#item.id do hash = (hash*31+item.id:byte(i))%256 end
    return palettes[hash%#palettes+1]
end

local function controller(cx, cy, size, alpha)
    local w,h = size,size*0.52
    draw.rect(cx-w/2,cy-h/2,w,h,0xDDE8F9,h*0.37,alpha*0.95)
    local x, arm = cx-w*0.23,w*0.095
    draw.rect(x-arm,cy-h*0.055,arm*2,h*0.11,0x25344B,1,alpha)
    draw.rect(x-h*0.055,cy-arm,h*0.11,arm*2,0x25344B,1,alpha)
    draw.circle(cx+w*0.19,cy-h*0.13,h*0.085,0x25344B,alpha)
    draw.circle(cx+w*0.32,cy+h*0.10,h*0.085,0x25344B,alpha)
end

local function paintCard(card, item, image)
    local x,y,w,h,r,a = card.x,card.y,card.w,card.h,card.radius,card.alpha
    local short = math.min(w,h)
    draw.shadow(x,y,w,h,0x131425,math.min(card.current and 7 or 5,short*0.085),
        r,0,math.min(card.current and 3 or 2,short*0.04),a*(card.current and 0.28 or 0.17))
    local colors = palette(item)
    draw.gradientRect(x,y,w,h,colors[1],colors[2],"diagonalDown",r,a)
    if image then
        draw.imageFit(image,x,y,w,h,"contain","center",a,"linear",0,0.5,0.5,r)
    else
        local size, iconY = short*0.42,y+h/2
        draw.circle(x+w/2,iconY,short*0.30,0xE2ECFF,a*0.12)
        if item.reference then
            draw.icon(item.reference,x+(w-size)/2,iconY-size/2,size,a)
        else
            controller(x+w/2,iconY,size,a)
        end
    end
    local font = math.min(20,short*0.20)
    if card.current and font >= 5 and (not image or item.sample) then
        draw.text(x+w/2,y+h*0.84+1,item.title,font,0x18202F,w-r*2,true,true,font*1.7,a,nil,centerInk)
        draw.text(x+w/2,y+h*0.84,item.title,font,0xF5F8FF,w-r*2,true,true,font*1.7,a,nil,centerInk)
    end
    if short > 2 then
        draw.strokeRect(x+0.5,y+0.5,w-1,h-1,0xE4ECFF,r,1,a*(card.current and 0.57 or 0.28))
    end
end

local function region(card, item)
    interaction.region({
        key="game."..item.id,
        shape={type="roundedRect",x=card.x,y=card.y,width=card.w,height=card.h,radius=card.radius},
        cursor="hand", tooltip=item.title, focusable=true,
        events={click={id="cover.select",value=item.id},doubleClick={id="cover.launch",value=item.id},
            wheel={id="carousel.wheel"},contextMenu={id="cover.menu",value=item.id}},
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
    local geometry = carousel.layout(w,h,preference,count)
    local cards = carousel.cards(geometry,model.position,count)
    local format = geometry.width < geometry.height and "portrait" or "landscape"
    local firstMissing
    if not model.preview then
        artwork.readPermissions(model.covers)
        for i=#cards,1,-1 do
            local card = cards[i]
            if card.alpha >= 0.25 then
                local image, missing = artwork.image(model.covers,model.items[card.index],format)
                card.image = image
                firstMissing = firstMissing or missing
            end
        end
        artwork.visible(model.covers,firstMissing)
    end
    for _,card in ipairs(cards) do
        local item = model.items[card.index]
        local image = model.preview and samples[format][item.id] or card.image
        paintCard(card,item,image)
        if not model.preview and card.alpha >= 0.25 then region(card,item) end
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
        elseif (id == "cover.launch" and model.clicked == item.id or
                id == "cover.select" and event.source == "keyboard") and item.availability == "available" then
            task.start("shell.openItem",{ref=item.reference})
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
    elseif e.kind == "schedule" then
        artwork.onSchedule(model.covers,e.id)
    elseif e.kind == "task.complete" then
        artwork.complete(model.covers,e)
    elseif e.kind == "settings.changed" then
        widget.invalidate()
    elseif e.kind == "visibility" and not e.visible then
        snap(model)
        animation.cancelFrame(FRAME)
    end
end

local function menu(_, model, request)
    if not request or request.id ~= "cover.menu" or not model.byId or not model.byId[request.value] then return end
    local id = request.value
    local entries = {{id="cover.choose",value=id,label=l10n.tr("lua_widget.game_cover_carousel.choose"),
        enabled=widget.hasPermission("filesystem.userSelected.read")}}
    if model.covers.handles[id] then
        entries[#entries+1] = {id="cover.clear",value=id,label=l10n.tr("lua_widget.game_cover_carousel.clear")}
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
        agentDescription="Sets the cover aspect ratio for this instance. Auto uses portrait covers when the widget is wider than tall, and landscape covers when it is taller than wide. A square widget uses portrait covers in Auto. Landscape and Portrait fix the card aspect ratio and requested platform artwork. The widget aspect still controls the wheel direction. A chosen local image takes priority and scales to fit the card.",
    }}},
    setup=setup,render=render,event=event,menu=menu,
})
