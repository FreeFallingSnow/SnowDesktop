local hunt=module.require("modules/pursuit.lua")
local gait=module.require("modules/gait.lua")
local clips = module.require("modules/clips.lua")
local function player()
    return assert(animation.create(resource.rive("marmalade"), {
        artboard = "Marmalade", animation = "Movement", width = 360, height = 300,
    }))
end
local actor = player()
local kitten = {}
-- Floating previews skip the release action. Keep the bed timeline untouched.
if widget.context().preview then
    kitten.seatedPreview = player()
    assert(kitten.seatedPreview:seek(clips.sit.start))
end
local lastSample

-- A single pose is shared by the bed and the floating surface. Only event
-- handlers sample the timeline. Repaint, capture and hover never advance it.
local function sample(model, name, progress, mirror)
    local clip = clips[name]
    local base = (mirror==nil and model.right or mirror) and clip.right or clip.start
    local ms = base + math.floor(clip.duration * math.max(0, math.min(progress, 1)) + 0.5)
    if ms == lastSample then return end
    assert(actor:seek(ms))
    lastSample = ms
end

-- Use the same transform for the drawing, hearts and pointer regions.
-- The seated rig pivots about its paws, the lifted rig about the grip.
function kitten.surface(c,m)
    if not m.away then return c.at(1,-4,clips.nestScale) end
    if m.hunt then return c end
    local s=clips.seatedScale
    return c.at(120*(1-s),(m.held and 100 or 178)*(1-s),s)
end

function kitten.draw(c,m)
    if m.hunt then return gait.draw(c,m.hunt) end
    draw.animation(m.pose or actor, c.x, c.y, 240*c.scale, 200*c.scale, 1)
end

function kitten.hearts(c, model)
    local t = model.heart
    if not t then return end
    local function heart(h)
        local alpha = math.min(1, (1-t)*4)
        h.path({{0,10},{-22,-4,-8,-17,0,-8},{8,-17,22,-4,0,10}},
            0xFF6274,0x512E2D,2.6,alpha)
        h.oval(-6,-5,2.5,1.6,0xFFF5DA,nil,nil,alpha)
    end
    if model.away then
        if model.right then c=c.mirror(240) end
        heart(c.at(181+6*t,78-32*t,.76))
        heart(c.at(204+4*t,53-25*t,.52))
    else
        heart(c.at(165+5*t,62-18*t,.8))
        heart(c.at(189+3*t,50-12*t,.55))
    end
end

function kitten.act(model, action)
    local pose=model.hunt
    model.action = action
    model.hunt, model.attack, model.stopped = nil, nil, nil
    model.turned,model.axial,model.profile = nil,nil,nil
    model.turnBack=nil
    if not model.playing then
        if action=="rest" and model.heading then
            model.goal=model.right and math.pi/2 or -math.pi/2
            local delta=model.heading-model.goal
            model.turnBack={yaw=math.atan(math.sin(delta),math.cos(delta)),
                x=pose and pose.center-120+pose.shift or 0,y=pose and pose.drop or 0}
        else
            model.goal,model.heading=nil,nil
        end
        model.aim=nil
    end
    model.started = time.monotonic()
    model.heart = nil
end

function kitten.follow(model,e)
    hunt.follow(model,e,time.monotonic())
end

local function idle(m, now)
    local phase = (now-m.epoch) % 5260
    if phase > 5030 then
        sample(m,m.away and "blink" or "doze",1-math.abs(phase-5145)/115)
        return true
    end
    local clip = m.away and "sit" or "loaf"
    sample(m,clip,((now-m.epoch)%clips[clip].duration)/clips[clip].duration)
    return false
end

local function play(m,now)
    local active=hunt.pose(m,now)
    gait.pose(m.hunt)
    return active
end

-- Returns true only for actions that need more than the quiet breathing timer.
function kitten.animate(m)
    local now = time.monotonic()
    local elapsed = now-m.started
    m.heart,m.hunt=nil,nil
    if m.reduced then
        if m.action=="pat" or m.action=="eat" then
            if elapsed < 900 then m.heart=.32 else m.action=nil end
        end
        if m.playing and m.aim then
            m.heading=m.goal
            play(m,now)
        elseif m.heart and m.action=="eat" then
            sample(m,m.away and "eat" or "nibble",.08)
        else
            sample(m,m.held and "held" or not m.away and "loaf" or "sit",m.held and .5 or 0)
        end
        return false
    end
    if m.held then
        local pull=(m.pull or 0)*math.exp(-math.max(0,now-(m.pullTime or now))/210)
        local sway=(m.right and -1 or 1)*pull+.11*math.sin(elapsed/350)
        sample(m,"held",.5+.44*sway)
        return math.abs(pull)>.02
    end
    local name = m.action
    if name=="eat" and elapsed < 1020 then
        sample(m,m.away and "eat" or "nibble",elapsed/1020)
        m.heart = elapsed/1020
    elseif name=="alert" and not m.away and elapsed<550 then
        sample(m,"peek",math.sin(math.pi*elapsed/550))
    elseif name=="alert" and m.away and elapsed<230 then
        sample(m,"blink",1-math.abs(elapsed-115)/115)
    elseif name=="rest" and m.turnBack and elapsed<120 then
        local u=elapsed/120
        local remaining=1-u*u*(3-2*u)
        m.heading=m.goal+m.turnBack.yaw*remaining
        m.turned=now
        play(m,now)
        m.hunt.shift=m.turnBack.x*remaining
        m.hunt.drop=m.turnBack.y*remaining
    elseif name=="rest" and elapsed<clips.crouch.duration then
        local start=m.turnBack and 120 or 0
        sample(m,"crouch",1-(elapsed-start)/(clips.crouch.duration-start))
    elseif name and clips[name] and elapsed<clips[name].duration then
        local t = elapsed/clips[name].duration
        sample(m,name,t)
        if name=="pat" then m.heart=t end
    else
        if m.action=="rest" then m.heading,m.goal,m.turnBack=nil,nil,nil end
        m.action=nil
        if m.playing then return play(m,now) end
        return idle(m,now)
    end
    return true
end

return kitten
