local canvas = module.require("modules/canvas.lua")
local bed = module.require("modules/bed.lua")
local kitten = module.require("modules/kitten.lua")

local props = module.require("modules/treats.lua")
local wand = module.require("modules/wand.lua")
local petId = "kitten"
local jarEvents = {click = {id = "feed"}, dragStart = {id = "snack.take"}}
local wandEvents = {click = {id = "play"}, dragStart = {id = "wand.take"}}
local bedEvents = {click = {id = "toggle"}, contextMenu = {id = "bed.menu", scope = "component"}}
local curledEvents = {click = bedEvents.click, contextMenu = bedEvents.contextMenu, dragStart = {id = "lift"}}
local petEvents = {click = {id = "pet"}, contextMenu = {id = "pet.menu"}}
local petSurface = {surface = "floating", floatingId = petId}
local pauseHidden = {whenHidden = "pause"}
local sceneWidth,sceneHeight=262,200
-- Give a large kitten room to step back from the toy. The extra space
-- is transparent and outside the interaction regions.
local petWidth,petHeight=288,272

-- The floating API uses DIPs. Use the desktop action's logical bounds
-- before opening either surface, so both inherit the actual bed scale.
local function sceneScale(ctx)
    local size=ctx.logicalSize
    return math.min(size.width/sceneWidth,size.height/sceneHeight)
end

local function setup(ctx)
    local now = time.monotonic()
    local model = {away=false, held=false, right=false, stride=0, epoch=now, started=now,
        reduced=ctx.accessibility.reducedMotion}
    if not model.reduced then schedule.every("idle",160,pauseHidden) end
    return model
end

local function render(_, model)
    local scene = canvas(sceneWidth, sceneHeight)
    local c = scene.at(5,-12)
    local hint
    if model.failed then
        hint = l10n.tr("lua_widget.desktop_kitten.retry")
    elseif model.away then
        hint = l10n.tr("lua_widget.desktop_kitten.recall")
    else
        hint = l10n.tr("lua_widget.desktop_kitten.release")
    end
    bed(c, model)
    props.jar(scene.at(225,115), model.lid or 1)
    if not model.away then kitten.hearts(kitten.surface(c,model),model) end
    -- While carrying the cat, allow a grip above the rim (the cat is
    -- usually held by its head). The jar and wand keep their own regions.
    if model.away then
        c.region("bed", 100, 98, 194, 142, 38, hint, bedEvents)
    else
        c.region("bed", 100, 115, 182, 106, 44, hint, bedEvents)
    end
    if not model.away then
        c.region("curled", 97, 88, 150, 86, 34, hint, curledEvents)
    end
    if not model.playing then
        wand.floor(scene.at(5,158), interaction.isHovered("wand"))
        scene.region("wand",126,173,233,31,13,l10n.tr("lua_widget.desktop_kitten.wand"),wandEvents)
    end
    scene.region("jar",225,115,58,83,14,l10n.tr("lua_widget.desktop_kitten.jar"),jarEvents)
end

local function floating(ctx, model)
    if ctx.floatingId == "snack" then
        props.fish(canvas().at(100,100,3.1))
        return
    elseif ctx.floatingId == "wand" then
        local w=model.wand
        if w then wand.draw(canvas(w.width,w.height),w) end
        return
    elseif ctx.floatingId ~= petId then
        return
    end
    local w=model.wand
    if w and w.cover then
        local b=w.cover
        wand.behind(canvas(b.width,b.height).at(-b.x,-b.y),w)
    end
    local shift=model.hunt and model.hunt.shift or 0
    local drop=model.hunt and model.hunt.drop or 0
    local frame=canvas(petWidth,petHeight).at((petWidth-240)/2+shift,(petHeight-200)/2+drop)
    local c = kitten.surface(frame,model)
    if not model.held and not model.hunt then
        c.oval(119,179,model.playing and 82 or 62,6,0x241524,nil,nil,0.16)
        c.oval(112,178,52,3,0x241524,nil,nil,0.10)
    end
    kitten.draw(c,model)
    kitten.hearts(c,model)
    if model.hunt then
        local h=model.hunt
        local hint=l10n.tr("lua_widget.desktop_kitten.pet")
        c.region("head",h.head[1],h.head[2],81,74,29,hint,petEvents,true)
        c.region("body",h.center,h.chest[2]+6,78,67,30,hint,petEvents,true)
        c.region("haunch",h.hip[1],h.hip[2]+9,64,70,26,hint,petEvents,true)
        return
    end
    if model.right then c=c.mirror(240) end
    local hint=l10n.tr("lua_widget.desktop_kitten.pet")
    local lean=model.action=="crouch" or model.action=="rise" or model.action=="rest"
    c.region("head",lean and 79 or 91,lean and 58 or 55,90,78,31,hint,petEvents,true)
    c.region("body",lean and 94 or 97,126,62,91,25,hint,petEvents,true)
    c.region("haunch",143,136,62,74,29,hint,petEvents,true)
end

-- Keep the standing silhouette about 1.5 times the 86-unit curled cat.
-- The rest of the floating canvas is room for the stride and effects.
local standingHeight, targetHeight = 148, 128
local function petSize(scale)
    local height=math.max(32,math.min(math.floor(2048*petHeight/petWidth),
        math.floor(petHeight*scale*targetHeight/standingHeight+.5)))
    return math.ceil(petWidth*height/petHeight),height
end

local function fitToBed(ctx,m)
    if not m.away or m.held or m.playing then return end
    local scale=sceneScale(ctx)
    if scale<=0 then return end
    local width,height=petSize(scale)
    if height==m.requestedHeight then return end
    if widget.updateFloating(petId,{width=width,height=height}) then
        m.requestedHeight=height
    end
end

local function petOptions(scale, dragging, lure)
    local width,height=petSize(scale)
    -- One landing box for both facings. Exclude the transparent stride
    -- canvas, shadow and effects. Playing an animation never moves the box.
    local halfWidth=65.5*(height/petHeight)/width
    local options = {
        width=width, height=height, padding=0, showHeader=false, background="none", focus="none",
        draggable=true, hitTest="regions", scope="instance", defaultTopmost=true,
        placement={anchor="bottomRight", inset=24}, rememberPosition=true,
        placementBounds={left=.5-halfWidth,right=.5+halfWidth,
            top=68.5/petHeight,bottom=216.5/petHeight,marginPx=5},
    }
    if lure then options.placement={anchor="widget"} end
    if dragging then options.startDrag=true end
    return options
end

local function release(m, dragging, lure, scale)
    local options=petOptions(scale,dragging,lure)
    m.away = widget.openFloating(petId,options)==true
    m.failed = not m.away
    if m.away then
        m.requestedHeight=options.height
        m.petScale=options.height/petHeight
        m.right, m.held = false, dragging or false
        kitten.act(m,"rise")
    end
end

local function home(m, failed)
    wand.depth(m.wand,nil)
    m.away,m.held,m.failed,m.right=false,false,failed,false
    m.playing,m.attack,m.moved,m.lured=nil,nil,nil,nil
    kitten.act(m,nil)
    schedule.after("bed.sync",1,pauseHidden)
end

local function recall(m)
    local _,reason=widget.closeFloating(petId)
    if reason=="notFound" then home(m,false) end
end

local function finishPlay(m,cancel)
    if cancel and m.lured and m.away then recall(m) end
    m.playing,m.wand,m.lured=nil,nil,nil
    m.attack,m.moved,m.range,m.high,m.strike=nil,nil,nil,nil,nil
    if m.away then kitten.act(m,"rest") end
    schedule.after("bed.sync",1,pauseHidden)
end

local function propOptions(id,scale)
    local playing=id=="wand"
    local held=playing and wand.pickup(scale)
    local size=playing and held.width or 64
    return {
        width=size,height=size,padding=0,background="none",showHeader=false,focus="none",
        hitTest="regions",startDrag=true,defaultTopmost=true,
        followerId=playing and petId or nil,followSpeed=playing and 285 or nil,
    },held
end

local function previewSurface(ctx,m,surface,id)
    if surface~="floating" or (ctx.surface~="desktop" and ctx.surface~="preview") then return nil end
    if id==petId then
        m.away,m.pose=true,kitten.seatedPreview
        return petOptions(sceneScale(ctx),false,false)
    end
    if id=="snack" or id=="wand" then
        local options,held=propOptions(id,sceneScale(ctx))
        if id=="wand" then m.wand=held end
        return options
    end
    return nil
end

local function take(m,id,scale)
    local playing=id=="wand"
    if playing and not m.away then
        release(m,false,true,scale)
        if not m.away then return end
        m.lured=true
    end
    local options,held=propOptions(id,scale)
    local accepted=widget.openFloating(id,options)
    if not playing then
        m.snack=accepted==true
        if m.snack then props.lid(m,true) end
    elseif accepted then
        m.wand=held
        m.playing=true
        kitten.act(m,"crouch")
    else
        finishPlay(m,true)
    end
end

local function propEvent(ctx,m,e)
    if e.floatingId=="wand" and m.wand and (e.action=="dragStart" or e.action=="dragMove") then
        wand.track(m,e,ctx.dpi.scaleX)
        return false
    end
    local released=e.action=="dragEnd"
    local gone=e.action=="closed" or e.action=="failed"
    if not released and not gone and e.action~="dragCancel" and
        not (e.action=="visibilityChanged" and not e.visible) then return false end
    if e.floatingId=="snack" and m.snack then
        m.snack=nil
        props.lid(m,false)
        local key=e.dropTargetKey
        local hit=m.away and e.dropFloatingId==petId and
            (key=="head" or key=="body" or key=="haunch")
        if released and (hit or (not m.away and not e.dropFloatingId and key=="curled")) then
            kitten.act(m,"eat")
        end
        schedule.after("bed.sync",1,pauseHidden)
    elseif e.floatingId=="wand" and m.wand then
        finishPlay(m,not released)
    else
        return false
    end
    if not gone then widget.closeFloating(e.floatingId) end
    return true
end

local function lifecycle(ctx,m,e)
    if e.action=="opened" or e.action=="boundsChanged" then
        m.petScale=math.min(e.width/petWidth,e.height/petHeight)
        return true
    end
    if e.action=="closed" or e.action=="failed" then
        home(m,e.action=="failed")
    elseif e.action=="followMove" and m.playing then
        wand.depth(m.wand,e,ctx.dpi.scaleX)
        kitten.follow(m,e)
    elseif e.action=="dragEnd" and e.reason=="move" and not e.dropFloatingId and
        (e.dropTargetKey=="bed" or e.dropTargetKey=="curled") then
        recall(m)
    elseif e.action=="dragStart" then
        m.held=true
        m.pull,m.pullTime=0,nil
        kitten.act(m,nil)
    elseif e.action=="dragMove" and m.held then
        m.pullTime=time.monotonic()
        m.pull=(m.pull or 0)*.72+math.max(-1,math.min(1,(e.travelX or 0)/11))*.28
    elseif e.action=="dragEnd" or e.action=="dragCancel" then
        m.held,m.pull,m.pullTime=false,nil,nil
        kitten.act(m,"land")
    elseif e.action=="visibilityChanged" and not e.visible then
        m.held=false
    elseif e.action~="visibilityChanged" then
        return false
    end
    return true
end

local function menu(_, model, request)
    local recall = {id = "recall", label = l10n.tr("lua_widget.desktop_kitten.recall"),
        icon = utf8.char(0xF480), iconFont = "fluent"}
    local pet = {id = "pet", label = l10n.tr("lua_widget.desktop_kitten.stroke"),
        icon = utf8.char(0xF479), iconFont = "fluent"}
    local feed = {id = "feed", label = l10n.tr("lua_widget.desktop_kitten.feed"),
        icon = utf8.char(0xEF00), iconFont = "fluent"}
    if request.id == "pet.menu" then return ui.menu({pet, feed, recall}) end
    if request.id ~= "bed.menu" then return end
    if model.away then return ui.menu({recall}) end
    local releaseItem = {id = "release", label = l10n.tr("lua_widget.desktop_kitten.release"),
        icon = utf8.char(0xF126), iconFont = "fluent"}
    return ui.menu({releaseItem, feed})
end

local function event(ctx,m,e)
    -- Use the desktop context only. A floating event reports the pet's
    -- own size, which would feed each resize back into the next one.
    if not e.floatingId and (e.kind=="resize" or e.kind=="visibility" or
        e.kind=="environment" or (e.kind=="schedule" and e.id=="idle")) then
        fitToBed(ctx,m)
    end
    if e.kind=="frame" and e.id=="wand.swing" then
        wand.advance(m)
        return
    elseif e.kind=="action" and e.id=="wand.turn" then
        if m.wand and e.floatingId=="wand" then wand.turn(m,e.delta) end
        return
    elseif e.kind=="frame" and e.id=="lid.fade" then
        props.fade(m)
        return
    elseif e.kind=="schedule" and e.id=="lid.close" then
        if not m.snack then props.lid(m,false) props.fade(m) end
        return
    elseif e.kind=="schedule" and e.id=="bed.sync" then
        props.fade(m)
    end
    if e.kind=="action" then
        if (e.id=="toggle" or e.id=="recall") and m.away then
            recall(m)
        elseif (e.id=="release" or e.id=="toggle" or e.id=="lift") and not m.away then
            release(m,e.id=="lift",false,sceneScale(ctx))
        elseif e.id=="pet" and e.floatingId==petId then
            kitten.act(m,"pat")
        elseif e.id=="feed" then
            if e.source~="contextMenu" then
                props.lid(m,true)
                schedule.after("lid.close",460,pauseHidden)
            end
            kitten.act(m,"eat")
        elseif e.id=="play" then
            kitten.act(m,"alert")
        elseif e.id=="snack.take" or e.id=="wand.take" then
            take(m,e.id=="snack.take" and "snack" or "wand",sceneScale(ctx))
        end
    elseif e.kind=="floating" then
        if e.floatingId==petId then
            if not lifecycle(ctx,m,e) then return end
        elseif not propEvent(ctx,m,e) then return end
    elseif e.kind=="environment" then
        m.reduced=ctx.accessibility.reducedMotion
        props.fade(m)
        if m.reduced then
            schedule.cancel("idle")
            if m.wand then
                wand.settle(m)
                widget.invalidate({surface="floating",floatingId="wand"})
            end
            kitten.act(m,nil)
        else
            schedule.every("idle",160,pauseHidden)
        end
    elseif e.kind=="frame" then
        if e.id~=m.driver then return end
    elseif e.kind~="schedule" and e.kind~="visibility" then
        return
    end

    local active=kitten.animate(m)
    local petEvent=e.floatingId==petId
    if m.away and not petEvent then widget.invalidate(petSurface) end
    if m.reduced and m.heart and (e.kind=="action" or e.kind=="floating") then
        schedule.after("smile.end",920,pauseHidden)
    end
    -- A drag prop disappears on release. Never leave the next frame on it.
    -- The desktop can finish a snack for the floating cat via bed.sync.
    if not active then
        m.driver=nil
    elseif petEvent or (not e.floatingId and (not m.away or m.action=="eat"
        or m.action=="alert" or m.action=="rest")) then
        local driver=petEvent and "pet.motion" or "bed.motion"
        if animation.requestFrame(driver) then m.driver=driver end
    end
end

return widget.define({
    name = l10n.tr("lua_widget.desktop_kitten.name"),
    showTitle = false, useCustomStyle = true, followPersonalizationDefault = false,
    settings = {
        presets = {{
            id = "transparent", label = l10n.tr("lua_widget.desktop_kitten.transparent"), default = true,
            values = {
                bg = 0, border = 0, alpha = 0, borderAlpha = 0, gradientEndA = 0,
                glassEnabled = false, acrylicEnabled = false, edgeHighlightEnabled = false,
            },
        }},
    },
    setup = setup, render = render, event = event, menu = menu,
    floating = floating, previewSurface = previewSurface,
})
