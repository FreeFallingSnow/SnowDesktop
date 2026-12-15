local clips = module.require("modules/clips.lua")
local actor = assert(animation.create(resource.rive("marmalade"), {
    artboard = "Marmalade", animation = "Movement", width = 360, height = 300,
}))
local kitten = {}
local lastSample

-- A single pose is shared by the bed and the floating surface. Only event
-- handlers sample the timeline. Repaint, capture and hover never advance it.
local function sample(model, name, progress)
    local clip = clips[name]
    local base = model.right and clip.right or clip.start
    local ms = base + math.floor(clip.duration * math.max(0, math.min(progress, 1)) + 0.5)
    if ms == lastSample then return end
    assert(actor:seek(ms))
    lastSample = ms
end

function kitten.draw(c)
    draw.animation(actor, c.x, c.y, 240*c.scale, 200*c.scale, 1)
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
    heart(c.at(151+t*7,48-t*26,.78))
    heart(c.at(28-t*3,66-t*26,.51))
end

function kitten.act(model, action)
    model.action = action
    model.braking, model.running = nil, nil
    model.started = time.monotonic()
    model.heart = nil
end

function kitten.follow(model, e)
    local now = time.monotonic()
    local dx, dy = e.travelX, e.travelY
    local distance = math.sqrt(dx*dx+dy*dy)
    model.range = math.sqrt(e.offsetX^2+e.offsetY^2)
    if math.abs(e.offsetX) > 14 then model.right = e.offsetX > 0 end
    if e.offsetY < -19 then model.high = true
    elseif e.offsetY > -9 then model.high = false end
    if distance > 0 then
        -- 92 art units per cycle at 180/240 DIP per unit. Track actual
        -- follower motion, including acceleration, rather than pointer speed.
        model.stride = (model.stride + distance) % 69
        model.moved = now
        -- The follower starts moving as soon as the wand leaves the bed.
        -- Interrupt the anticipation pose on the first real stride.
        if model.range > 53 then model.action = nil end
    end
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

local function play(m, now)
    local running = m.moved and now-m.moved < 105 and m.range > 53
    if running then
        m.attack, m.braking, m.running = nil, nil, true
        sample(m,"trot",m.stride/69)
        return false -- the next followMove drives the next footfall
    end
    if m.running then
        m.running, m.braking = nil, now
    end
    if m.braking then
        local stop=m.stride<34.5 and "brakeNear" or "brakeFar"
        local progress=(now-m.braking)/clips[stop].duration
        if progress<1 then
            sample(m,stop,progress)
            return true
        end
        m.attack,m.braking=m.braking+clips[stop].duration,nil
    end
    if not m.attack then m.attack = now end
    local t = (now-m.attack) % 1580
    if (m.range and m.range > 82) or t<160 or t>=1220 then
        m.strike=nil
        sample(m,"ready",t%420/420)
    else
        -- Pick the height once per swing. A moving target must not pop a
        -- raised paw onto a different trajectory halfway through a swipe.
        local side=t<732 and "near" or "far"
        if m.strike~=side then
            m.strike, m.height=side,m.high
        end
        sample(m,m.height and "reach" or "bat",(t-160)/1060)
    end
    return true
end

-- Returns true only for actions that need more than the quiet breathing timer.
function kitten.animate(m)
    local now = time.monotonic()
    local elapsed = now-m.started
    m.heart = nil
    if m.reduced then
        if m.action=="pat" or m.action=="eat" then
            if elapsed < 900 then m.heart=.32 else m.action=nil end
        end
        sample(m,m.held and "held" or not m.away and "loaf" or m.playing and "ready" or "sit",0)
        return false
    end
    if m.held then
        sample(m,"held",(elapsed%800)/800)
        return false
    end
    local name = m.action
    if name=="eat" and elapsed < 1020 then
        sample(m,m.away and "eat" or "nibble",(elapsed%340)/340)
        m.heart = elapsed/1020
    elseif name=="alert" and not m.away and elapsed<550 then
        sample(m,"rise",math.sin(math.pi*elapsed/550)*.55)
    elseif name=="alert" and m.away and elapsed<2*clips.crouch.duration+clips.bat.duration then
        local t=elapsed-clips.crouch.duration
        if t<0 then sample(m,"crouch",elapsed/clips.crouch.duration)
        elseif t<clips.bat.duration then sample(m,"bat",t/clips.bat.duration)
        else sample(m,"crouch",1-(t-clips.bat.duration)/clips.crouch.duration) end
    elseif name=="rest" and elapsed<clips.crouch.duration then
        sample(m,"crouch",1-elapsed/clips.crouch.duration)
    elseif name and clips[name] and elapsed<clips[name].duration then
        local t = elapsed/clips[name].duration
        sample(m,name,t)
        if name=="pat" then m.heart=t end
    else
        m.action=nil
        if m.playing then return play(m,now) end
        return idle(m,now)
    end
    return true
end

return kitten
