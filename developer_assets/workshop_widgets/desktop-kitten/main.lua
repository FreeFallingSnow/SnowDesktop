local canvas = module.require("modules/canvas.lua")
local bed = module.require("modules/bed.lua")
local kitten = module.require("modules/kitten.lua")

local props = module.require("modules/treats.lua")
local petId = "kitten"
local canFloat = widget.hasFeature("widget.floating")
local canDragOut = canFloat and widget.hasFeature("widget.floating.dragDrop")
local canPin = canFloat and widget.hasFeature("widget.floating.defaultTopmost")
local canFollow = canDragOut and widget.hasFeature("widget.floating.followDrag")
local jarEvents = {click = {id = "feed"}, dragStart = canDragOut and {id = "snack.take"} or nil}
local wandEvents = {click = {id = "play"}, dragStart = canDragOut and {id = "wand.take"} or nil}
local bedEvents = {click = {id = "toggle"}, contextMenu = {id = "bed.menu", scope = "component"}}
local curledEvents = {click = bedEvents.click, contextMenu = bedEvents.contextMenu, dragStart = {id = "lift"}}
local petEvents = {click = {id = "pet"}, contextMenu = {id = "pet.menu"}}
local petSurface = {surface = "floating", floatingId = petId}
local pauseHidden = {whenHidden = "pause"}
local function react(model, kind)
    local frame = model.away and "pet.motion" or "bed.motion"
    local duration = kind == "cuddle" and 960 or 360
    local moving = animation.requestFrame(frame)
    if not moving then
        if kind ~= "cuddle" then return end
        schedule.after("smile.end", duration, pauseHidden)
    end
    model.reaction = {
        kind = kind, frame = frame, start = time.monotonic(),
        duration = duration, still = not moving,
    }
end

local function setup(ctx)
    if not ctx.accessibility.reducedMotion then
        schedule.after("blink", 4500, pauseHidden)
    end
    return {away = false, held = false, blink = false, glance = 0}
end

local function poseFor(model, hovered)
    local reaction = model.reaction
    local t = reaction and math.min(1, (time.monotonic() - reaction.start) / reaction.duration) or 1
    local happy = t < 1 and reaction.kind == "cuddle"
    local lift, swish = 0, model.glance * 0.45
    if happy and reaction.still then
        t = 0.25
    elseif happy then
        lift = 7 * math.sin(math.min(t * 1.8, 1) * math.pi)
        swish = swish * t + (1 - t) * math.sin(t * math.pi * 4)
    elseif t < 1 then
        -- A brief, damped landing after release or a drag.
        lift = 7 * (1 - t)^2 * math.cos(t * math.pi * 2)
    end
    local eating = model.bites ~= nil
    local chew = eating and model.bites % 2 == 0
    local playing = model.playing or model.alert
    local step = playing and (model.step or -1) or 0
    if eating then
        lift, t = chew and -2 or 1, 1 - model.bites / 7
    elseif playing then
        lift, swish = 1, step * 0.7
    end
    return {
        happy = happy or eating, held = model.held, chew = chew, playing = playing,
        left = step == -1, right = step == 1,
        blink = model.blink and not playing and not model.held and not hovered,
        gaze = playing and (model.lookX or -3) or (hovered or model.held) and 0 or model.glance,
        lookY = playing and (model.lookY or -3) or 0,
        peek = playing and 5 or hovered and 4 or 0,
        lift = model.held and 7 or lift,
        swish = swish,
        progress = t,
    }
end

local function affection(c, pose)
    if not pose.happy then return end
    local t = pose.progress
    local opacity = math.min(1, (1 - t) * 4)
    kitten.heart(c.at(134 + t * 8, 48 - t * 30, 0.85 + 0.3 * t), opacity)
    kitten.heart(c.at(14 - t * 3, 59 - t * 25, 0.62), opacity)
end

local function render(_, model)
    local scene = canvas(262, 200)
    local c = scene.at(5,-12)
    local pose = poseFor(model, interaction.isHovered("bed") or interaction.isHovered("curled"))
    local hint
    if not canFloat then
        hint = l10n.tr("lua_widget.desktop_kitten.stay")
    elseif model.failed then
        hint = l10n.tr("lua_widget.desktop_kitten.retry")
    elseif model.away then
        hint = l10n.tr("lua_widget.desktop_kitten.recall")
    else
        hint = l10n.tr("lua_widget.desktop_kitten.release")
    end
    bed(c, pose, model.away)
    props.jar(scene.at(225,115), model.snack or interaction.isHovered("jar"))
    if not model.away then affection(c, pose) end
    c.region("bed", 100, 115, 182, 106, 44, hint, bedEvents)
    if not model.away then
        c.region("curled", 95, 91, 140, 76, 33, hint, canDragOut and curledEvents or bedEvents)
    end
    if not model.playing then
        props.wand(scene.at(5,158), interaction.isHovered("wand"))
        scene.region("wand",126,173,233,31,13,l10n.tr("lua_widget.desktop_kitten.wand"),wandEvents)
    end
    scene.region("jar",225,115,58,83,14,l10n.tr("lua_widget.desktop_kitten.jar"),jarEvents)
end

local function floating(ctx, model)
    local c = canvas()
    if ctx.floatingId == "snack" then
        props.fish(c.at(100,100,3.1))
        return
    elseif ctx.floatingId == "wand" then
        props.lure(c)
        return
    elseif ctx.floatingId ~= petId then
        return
    end
    local hovering = interaction.isHovered("head") or interaction.isHovered("body") or interaction.isHovered("haunch")
    local pose = poseFor(model, hovering)
    if model.playing and pose.gaze > 0 then
        c, pose.gaze = c.mirror(200), -pose.gaze
    end
    if model.playing and model.chasing then
        kitten.chasing(c, pose)
        return
    end
    kitten.sitting(c, pose)
    affection(c, pose)
    -- Keep the corners, the heart effects and the swinging tail click-through.
    local hint = l10n.tr("lua_widget.desktop_kitten.pet")
    c.region("head", 72, 52, 84, 62, 22, hint, petEvents, true)
    c.region("body", 76, 125, 54, 111, 20, hint, petEvents, true)
    c.region("haunch", 116, 142, 64, 69, 28, hint, petEvents, true)
end

local function toggle(model, dragging, fromBed)
    if not canFloat then
        react(model, "cuddle")
        return
    end
    if model.away then
        local _, reason = widget.closeFloating(petId)
        if reason == "notFound" then
            model.away, model.held, model.reaction = false, false, nil
        end
        return
    end
    local options = {
        width = 156, height = 156, padding = 0,
        showHeader = false, background = "none", focus = "none",
        draggable = true, hitTest = "regions", scope = "page",
        placement = {anchor = "bottomRight", inset = 24}, rememberPosition = true,
    }
    if fromBed then options.placement = {anchor = "widget"} end
    if canPin then options.defaultTopmost = true end
    if dragging and canDragOut then options.startDrag = true end
    local accepted = widget.openFloating(petId, options)
    model.away = accepted == true
    model.failed = not accepted
end

-- A schedule belongs to the desktop even when the event came from a
-- short-lived prop. Repaint the pet separately if it has already left.
local function refresh(model)
    schedule.after("bed.sync", 1, pauseHidden)
    if model.away then widget.invalidate(petSurface) end
end

local function feed(model, reduced)
    model.bites = reduced and 3 or 6
    schedule.after("chew", reduced and 920 or 160, pauseHidden)
    refresh(model)
end

local function finishPlay(model, cancel)
    if cancel and model.lured then widget.closeFloating(petId) end
    model.lured, model.playing, model.alert = nil, nil, nil
    model.step, model.lookX, model.lookY, model.chasing = nil, nil, nil, nil
    refresh(model)
end

local function take(model, id)
    local wand = id == "wand"
    if wand and canFollow and not model.away then
        toggle(model, false, true)
        model.lured = model.away
    end
    local size = wand and 124 or 64
    local accepted = widget.openFloating(id, {
        width = size, height = size, padding = 0, background = "none",
        showHeader = false, focus = "none", hitTest = "regions", startDrag = true,
        defaultTopmost = canPin or nil,
        followerId = wand and canFollow and model.away and petId or nil,
    })
    if wand and accepted then
        model.playing, model.alert = true, nil
        if model.away then widget.invalidate(petSurface) end
    elseif wand then
        finishPlay(model, true)
    else
        model.snack = accepted
    end
end

local function propEvent(ctx, model, e)
    local released = e.action == "dragEnd"
    local gone = e.action == "closed" or e.action == "failed"
    if not released and not gone and e.action ~= "dragCancel" and
        not (e.action == "visibilityChanged" and not e.visible) then return end
    if e.floatingId == "snack" and model.snack then
        model.snack = nil
        local key = e.dropTargetKey
        local hit = model.away and e.dropFloatingId == petId and
            (key == "head" or key == "body" or key == "haunch")
        if released and (hit or (not model.away and not e.dropFloatingId and key == "curled")) then
            feed(model, ctx.accessibility.reducedMotion)
        else
            schedule.after("bed.sync", 1, pauseHidden)
        end
    elseif e.floatingId == "wand" and model.playing then
        finishPlay(model, not released)
    end
    if not gone then widget.closeFloating(e.floatingId) end
end

local function lifecycle(model, e, reduced)
    if e.action == "closed" or e.action == "failed" then
        model.away, model.held, model.reaction = false, false, nil
        model.failed = e.action == "failed"
        -- Floating callbacks repaint only their own surface. A one-shot desktop
        -- event restores the bed even when the user closed the pet via the host.
        schedule.after("bed.sync", 1, pauseHidden)
    elseif e.action == "followMove" and model.playing then
        model.lookX = math.max(-4,math.min(4,e.offsetX / 12))
        model.lookY = math.max(-3,math.min(3,e.offsetY / 14))
        model.chasing = not reduced and e.offsetX^2 + e.offsetY^2 > 78^2
        if not model.chasing then
            model.step = -1
        else
            model.step = math.floor(time.monotonic() / 135) % 2 == 0 and -1 or 1
        end
    elseif e.action == "dragEnd" and e.reason == "move" and not e.dropFloatingId and
        (e.dropTargetKey == "bed" or e.dropTargetKey == "curled") then
        widget.closeFloating(petId)
    elseif e.action == "opened" or e.action == "dragEnd" then
        model.held = false
        react(model, "land")
    elseif e.action == "dragStart" then
        model.held, model.reaction = true, nil
    elseif e.action == "dragCancel" or
        (e.action == "visibilityChanged" and not e.visible) then
        model.held, model.reaction = false, nil
    end
end

local function menu(_, model, request)
    local recall = {id = "recall", label = l10n.tr("lua_widget.desktop_kitten.recall"),
        icon = utf8.char(0xF480), iconFont = "fluent"}
    local pet = {id = "pet", label = l10n.tr("lua_widget.desktop_kitten.stroke"),
        icon = utf8.char(0xF479), iconFont = "fluent"}
    if request.id == "pet.menu" then return ui.menu({pet, recall}) end
    if request.id ~= "bed.menu" then return end
    if not canFloat then return ui.menu({pet}) end
    if model.away then return ui.menu({recall}) end
    return ui.menu({{id = "release", label = l10n.tr("lua_widget.desktop_kitten.release"),
        icon = utf8.char(0xF126), iconFont = "fluent"}})
end

local function event(ctx, model, e)
    if e.kind == "action" and e.id == "toggle" then
        toggle(model)
    elseif e.kind == "action" and e.id == "lift" and not model.away and canDragOut then
        toggle(model, true)
    elseif e.kind == "action" and e.id == "release" and not model.away then
        toggle(model)
    elseif e.kind == "action" and e.id == "recall" and model.away then
        toggle(model)
    elseif e.kind == "action" and e.id == "pet" and (not canFloat or e.floatingId == petId) then
        react(model, "cuddle")
    elseif e.kind == "action" and e.id == "feed" then
        feed(model, ctx.accessibility.reducedMotion)
    elseif e.kind == "action" and e.id == "play" then
        model.alert = true
        schedule.after("play.end", 900, pauseHidden)
        if model.away then widget.invalidate(petSurface) end
    elseif e.kind == "action" and canDragOut and (e.id == "snack.take" or e.id == "wand.take") then
        take(model, e.id == "snack.take" and "snack" or "wand")
    elseif e.kind == "floating" and e.floatingId == petId then
        lifecycle(model, e, ctx.accessibility.reducedMotion)
    elseif e.kind == "floating" then
        propEvent(ctx, model, e)
    elseif e.kind == "schedule" and e.id == "chew" and model.bites then
        model.bites = model.bites - 1
        if model.bites == 0 or ctx.accessibility.reducedMotion then
            model.bites = nil
        else
            schedule.after("chew", 160, pauseHidden)
        end
        if model.away then widget.invalidate(petSurface) end
    elseif e.kind == "schedule" and e.id == "play.end" then
        model.alert = nil
        if model.away then widget.invalidate(petSurface) end
    elseif e.kind == "visibility" and not e.visible then
        model.held, model.reaction = false, nil
    elseif e.kind == "frame" and model.reaction and not model.reaction.still and e.id == model.reaction.frame then
        local r = model.reaction
        if time.monotonic() - r.start >= r.duration or not animation.requestFrame(e.id) then
            model.reaction = nil
        end
    elseif e.kind == "schedule" and e.id == "smile.end" and model.reaction and model.reaction.still then
        model.reaction = nil
        if model.away then widget.invalidate(petSurface) end
    elseif e.kind == "schedule" and e.id == "blink" then
        model.blink = not model.blink and not ctx.accessibility.reducedMotion
        if not model.blink then
            model.glance = model.glance > 0 and -1.6 or 1.6
        end
        if not ctx.accessibility.reducedMotion then
            schedule.after("blink", model.blink and 190 or 5100, pauseHidden)
        end
        if model.away then widget.invalidate(petSurface) end
    elseif e.kind == "environment" then
        model.blink, model.glance, model.reaction = false, 0, nil
        if ctx.accessibility.reducedMotion then
            schedule.cancel("blink")
        else
            schedule.after("blink", 4500, pauseHidden)
        end
        if model.away then widget.invalidate(petSurface) end
    end
end

return widget.define({
    name = l10n.tr("lua_widget.desktop_kitten.name"),
    showTitle = false, useCustomStyle = true, followPersonalizationDefault = false,
    alpha = 0, borderAlpha = 0, gradientEndA = 0,
    glassEnabled = false, acrylicEnabled = false, edgeHighlightEnabled = false,
    setup = setup, render = render, event = event, menu = menu,
    floating = canFloat and floating or nil,
})
