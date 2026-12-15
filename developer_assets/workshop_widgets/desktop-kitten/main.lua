local canvas = module.require("modules/canvas.lua")
local bed = module.require("modules/bed.lua")
local kitten = module.require("modules/kitten.lua")

local petId = "kitten"
local canFloat = widget.hasFeature("widget.floating")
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
    return {
        happy = happy, held = model.held,
        blink = model.blink and not model.held and not hovered,
        gaze = (hovered or model.held) and 0 or model.glance,
        peek = hovered and 4 or 0,
        lift = model.held and 7 or lift,
        swish = swish,
        progress = t,
    }
end

local function affection(c, pose)
    if not pose.happy then return end
    local t = pose.progress
    local opacity = math.min(1, (1 - t) * 4)
    kitten.heart(c.at(170 + t * 8, 48 - t * 30, 0.85 + 0.3 * t), opacity)
    kitten.heart(c.at(14 - t * 3, 59 - t * 25, 0.62), opacity)
end

local function render(_, model)
    local c = canvas()
    local pose = poseFor(model, interaction.isHovered("bed"))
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
    if not model.away then affection(c, pose) end
    local top = model.away and 58 or 24
    c.region("bed", 100, (top + 182)/2, 180, 182-top, 49, hint, "toggle")
end

local function floating(ctx, model)
    if ctx.floatingId ~= petId then return end
    local c = canvas()
    local hovering = interaction.isHovered("head") or interaction.isHovered("body")
    local pose = poseFor(model, hovering)
    kitten.sitting(c, pose)
    affection(c, pose)
    -- Keep the corners, the heart effects and the swinging tail click-through.
    local hint = l10n.tr("lua_widget.desktop_kitten.pet")
    c.region("head", 88, 77, 126, 96, 33, hint, "pet", true)
    c.region("body", 88, 148, 104, 68, 27, hint, "pet", true)
end

local function toggle(model)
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
    local accepted = widget.openFloating(petId, {
        width = 156, height = 156, padding = 0,
        showHeader = false, background = "none", focus = "none",
        draggable = true, hitTest = "regions", scope = "page",
        placement = {anchor = "bottomRight", inset = 24}, rememberPosition = true,
    })
    model.away = accepted == true
    model.failed = not accepted
end

local function lifecycle(model, e)
    if e.action == "closed" or e.action == "failed" then
        model.away, model.held, model.reaction = false, false, nil
        model.failed = e.action == "failed"
        -- Floating callbacks repaint only their own surface. A one-shot desktop
        -- event restores the bed even when the user closed the pet via the host.
        schedule.after("bed.sync", 1, pauseHidden)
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

local function event(ctx, model, e)
    if e.kind == "action" and e.id == "toggle" then
        toggle(model)
    elseif e.kind == "action" and e.id == "pet" and e.floatingId == petId then
        react(model, "cuddle")
    elseif e.kind == "floating" and e.floatingId == petId then
        lifecycle(model, e)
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
    setup = setup, render = render, event = event,
    floating = canFloat and floating or nil,
})
