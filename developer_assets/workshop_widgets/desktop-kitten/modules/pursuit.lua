-- Directions are continuous. Zero faces the viewer and pi points away.
-- Work in the cat's sagittal plane, then project at the current heading.
local hunt = {}
local abs, sin, cos, pi, sqrt = math.abs, math.sin, math.cos, math.pi, math.sqrt
local min, max = math.min, math.max
local function lerp(a,b,t) return a+(b-a)*t end
local function smooth(t)
    t=max(0,min(1,t))
    return t*t*(3-2*t)
end
local function length(x,y) return sqrt(x*x+y*y) end
local function point(x,y) return {x,y} end
local function tween(p,q,k) return point(lerp(p[1],q[1],k),lerp(p[2],q[2],k)) end

-- Intersect two circles. The elbow flexes back, the knee forward. Reach
-- limits move the pad instead of stretching a bone through a distant target.
local function hinge(a,b,upper,lower,sign)
    local dx,dy=b[1]-a[1],b[2]-a[2]
    local d=length(dx,dy)
    if d<.001 then dx,dy,d=0,1,1 end
    local x,y=dx/d,dy/d
    d=max(abs(upper-lower)+.01,min(upper+lower-.01,d))
    local along=(d*d+upper*upper-lower*lower)/(2*d)
    local offset=sign*sqrt(max(0,upper*upper-along*along))
    return point(a[1]+along*x-offset*y,a[2]+along*y+offset*x),
        point(a[1]+d*x,a[2]+d*y)
end

-- Stance covers half a cycle. Ease through the toe-off and landing
-- velocities while the paw is in the air, with the wrist trailing the elbow.
local function stride(t)
    t=t%1
    if t<=.5 then return 84*(.25-t),0,0 end
    local w=2*t-1
    return -21+42*smooth(w)-42*w*(1-w)*(1-2*w),sin(pi*w)^2,sin(2*pi*w)
end

function hunt.follow(m,e,now)
    local x,y=e.offsetX,e.offsetY
    m.range=length(x,y)
    m.aim=point(120+x/.75,100+y/.75)
    if m.range>5 then m.goal=math.atan(x,y) end
    -- Preserve the complete target direction when the follower brakes.
    local distance=length(e.travelX,e.travelY)
    if distance>0 then
        m.stride=(m.stride+distance)%63
        m.moved=now
        if m.range>49 then m.action=nil end
    end
end

local function leg(project,front,side,t,run,brace,press,step)
    local u,lift,roll=stride(t)
    local v=side*(front and 13 or 15)
    local start=front and 25 or -24
    local pad=front and 35 or -27
    local x=lerp(start, start+u*(front and .28 or .14),run)
    local elevation=(front and 48 or 52)+step+(front and -5 or 0)*brace+press
    local root=point(x,-elevation)
    local foot=point(pad+u*run,-lift*run*(front and 14 or 12))
    local joint,ankle
    if front then
        joint,foot=hinge(root,foot,25,34,1)
    else
        local angle=.40+.015*u*run+.38*run*lift
        ankle=point(foot[1]-18*sin(angle),foot[2]-18*cos(angle))
        joint,ankle=hinge(root,ankle,23,26,-1)
        foot=point(ankle[1]+18*sin(angle),ankle[2]+18*cos(angle))
    end
    return {front=front,side=side,root=project(root,v),joint=project(joint,v),
        ankle=ankle and project(ankle,v),foot=project(foot,v),roll=roll*run}
end

function hunt.pose(m,now)
    local dt=min(65,max(0,now-(m.turned or now-30)))
    m.turned=now
    local yaw=m.heading or (m.right and pi/2 or -pi/2)
    local target=m.goal or yaw
    local delta=math.atan(sin(target-yaw),cos(target-yaw))
    local limit=dt*.012
    yaw=yaw+min(limit,max(-limit,delta))
    yaw=math.atan(sin(yaw),cos(yaw))
    m.heading=yaw
    if abs(sin(yaw))>.12 then m.right=sin(yaw)>0 end
    local dx,dy=sin(yaw),cos(yaw)
    local t=m.stride/63
    local running=m.moved and now-m.moved<95 and m.range>49
    if running then
        m.attack,m.stopped=nil,nil
    elseif not m.stopped then
        m.stopped=m.moved and now or now-200
    end
    local run=running and 1 or 1-smooth((now-m.stopped)/185)
    local ready=m.aim and m.range>=5 and m.range<=49 and abs(delta)<.47 and run<.03
    if not ready then m.attack=nil end
    if ready and not m.attack then m.attack=now end
    local elapsed=m.attack and (now-m.attack)%1550 or 0
    local w=((elapsed-130)%620)/620
    local active=elapsed>=130 and elapsed<1370 and not m.reduced
    local reach=active and smooth((w-.05)/.36)*(1-smooth((w-.55)/.41)) or 0
    local side=elapsed<750 and 1 or -1
    local lift=active and sin(pi*w)^2 or 0
    local room=min(29,max(0,64-(m.range or 60)/.75))
    local center=120-min(17,11+room)*dx*reach
    local ground=164-12*abs(dy)-min(10,room)*dy*reach
    local wave=run*(1.9*cos(4*pi*t))
    local high=m.aim and max(0,min(1,(135-m.aim[2])/82)) or 0
    local press=reach*(5+15*high)
    local function project(p,v)
        return point(center+p[1]*dx+v*dy,ground+.45*(p[1]*dy-v*dx)+p[2])
    end
    local pose={dx=dx,dy=dy,center=center,yaw=yaw,ground=ground,legs={},run=run,
        phase=t,pulse=sin(now*.004),reach=reach}
    pose.hip=project(point(-24,-54-wave),0)
    pose.chest=project(point(25,-49-wave-press),0)
    pose.back=abs(yaw)>=pi*.7
    pose.front=dy>=.73
    local headLift=reach*(4+4*high)
    pose.head=project(point(45-3*reach,-75-.48*wave-press-headLift),0)
    pose.head[2]=max(55,pose.head[2])
    if pose.back then
        pose.head[1]=center+42*dx
        pose.head[2]=max(56,ground-92+6*abs(dx)-wave*.5-6*reach)
    end
    for _,s in ipairs({-1,1}) do
        for _,front in ipairs({false,true}) do
            local phase=t+(s==1 and 0 or .5)+(front and 0 or .5)
            local moving=front and s==side and reach>0
            local limb=leg(project,front,s,phase,run,1-run,front and press or 0,wave)
            limb.near=(front and dy or -dy)-s*dx>0
            if pose.back or pose.front then limb.near=(front==pose.front) end
            if moving then
                -- The returned offset is already relative to the moving pet
                -- centre. Keep the short contact hold on the actual bead.
                local aim=tween(limb.foot,m.aim,reach)
                aim[2]=aim[2]-13*lift*(1-reach)
                local bend=abs(dx)<.46 and -side*(dy>0 and 1 or -1) or (dx>0 and 1 or -1)
                local d=length(aim[1]-limb.root[1],aim[2]-limb.root[2])
                if d>59 then
                    limb.root=tween(limb.root,aim,min(15,d-59)/d)
                end
                local joint,pad=hinge(limb.root,aim,25,34,bend)
                limb.joint=tween(limb.joint,joint,smooth(reach*2))
                limb.foot=pad
            end
            pose.legs[#pose.legs+1]=limb
        end
    end
    m.hunt=pose
    return abs(delta)>.005 or (not m.reduced and (not running and (run>0 or ready)))
end
return hunt
