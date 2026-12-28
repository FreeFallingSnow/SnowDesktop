-- Directions are continuous. Zero faces the viewer and pi points away.
-- Work in the cat's sagittal plane, then project at the current heading.
local hunt = {}
local abs, sin, cos, pi, sqrt = math.abs, math.sin, math.cos, math.pi, math.sqrt
local min, max = math.min, math.max
local strideLength=84
local shoulderHeight,hipHeight=50,52
local function lerp(a,b,t) return a+(b-a)*t end
local function smooth(t)
    t=max(0,min(1,t))
    return t*t*(3-2*t)
end
local function length(x,y) return sqrt(x*x+y*y) end
-- Use shorter steps into the screen. Stance still travels the full
-- distance in both screen axes, independently of perspective on the body.
local function stepScale(dy) return sqrt(1-.64*dy*dy) end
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

-- The diagonal pair supports the kitten for 43% of a cycle. The toe
-- rolls off the ground, passes under the chest and reaches before contact.
-- Ground-relative speed is zero throughout stance and at both boundaries.
local function stride(t)
    t=t%1
    local stance=.43
    if t<=stance then return strideLength*(stance*.5-t),0,0 end
    local w=(t-stance)/(1-stance)
    local travel=strideLength*(stance*(smooth(w)-.5)-(1-stance)*w*(1-w)*(1-2*w))
    return travel,sin(pi*w)^1.45,sin(2*pi*w)
end

function hunt.follow(m,e,now)
    local x,y=e.offsetX,e.offsetY
    m.range=length(x,y)
    -- The host brakes at a fixed DIP distance. Only the skeletal target
    -- and foot travel belong in the artboard coordinate system.
    m.aim=point(120+x/m.petScale,100+y/m.petScale)
    if m.range>5 then m.goal=math.atan(x,y) end
    -- Preserve the complete target direction when the follower brakes.
    local distance=length(e.travelX,e.travelY)
    if distance>0 then
        m.stride=(m.stride+distance/(m.petScale*stepScale(e.travelY/distance)))%strideLength
        m.moved=now
        if m.range>49 then m.action=nil end
    end
end

-- Solve the wrist (or hock) before the upper two segments. In stance
-- the pad travels at ground speed. Toe-off folds the paw under the forearm.
local function leg(project,front,side,t,run,press,step,dy,perspective)
    local u,lift,roll=stride(t)
    u,lift,roll=u*run*stepScale(dy),lift*run,roll*run
    local v=side*(front and 12 or 14)
    local start=front and 30 or -33
    local pad=front and 37 or -36
    local x=start+u*(front and .35 or .17)
    local height=(front and shoulderHeight or hipHeight)+3*run+step+press
    local root=point(x,-height)
    local foot=point(pad+u,-lift*(front and 14 or 12))
    local angle=front and (.31+.015*u-.87*lift*roll) or (.23+.013*u+.25*lift)
    local pawLength=front and 12 or 19
    local distal=point(pawLength*sin(angle),pawLength*cos(angle))
    local wrist=point(foot[1]-distal[1],foot[2]-distal[2])
    local joint
    if front then
        joint,wrist=hinge(root,wrist,24,28,1)
    else
        joint,wrist=hinge(root,wrist,23,26,-1)
    end
    foot=point(wrist[1]+distal[1],wrist[2]+distal[2])
    local knee,ankle,toe=project(joint,v),project(wrist,v),project(foot,v)
    local depth=(1-perspective)*u*dy
    knee[2]=knee[2]+.32*depth
    ankle[2]=ankle[2]+.8*depth
    toe[2]=toe[2]+depth
    return {front=front,side=side,root=project(root,v),joint=knee,
        wrist=ankle,foot=toe,roll=roll,lift=lift,travel=u}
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
    -- Keep a small angular dead band across silhouettes. Otherwise a
    -- stationary lure near a diagonal can switch the drawing every tick.
    m.axial=abs(dx)<(m.axial and .435 or .34)
    m.profile=abs(dy)<(m.profile and .435 or .34)
    local diagonal=not (m.axial or m.profile)
    local frontView,backView=m.axial and dy>0,m.axial and dy<0
    local t=m.stride/strideLength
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
    local room=m.aim and max(0,64-length(m.aim[1]-120,m.aim[2]-100)) or 0
    local center,shift=120,0
    -- Seen from behind, stop with the bead just above the ears. The
    -- feathers can pass behind the head while the bead stays visible.
    local drop=m.aim and smooth((-dy-.76)/.18)*min(36,max(0,m.aim[2]-24)) or 0
    local settle=m.aim and (1-run)*smooth((55-m.range)/6)*smooth(m.range/5) or 0
    if settle>0 then
        -- Step under the chosen paw when facing the viewer. In profile,
        -- give the paw room in front of the muzzle before reaching up.
        local align
        if frontView then
            align=m.aim[1]-side*6*reach
        elseif backView then
            align=m.aim[1]+side*3*reach
        else
            local clearance=diagonal and 73 or 94+5*max(0,-dy)
            align=m.aim[1]-(dx>0 and 1 or -1)*clearance
        end
        -- The preparatory step happens once as we brake. Do not slide
        -- every planted paw back and forth during each swat.
        local desired=lerp(120,min(176,max(64,align)),settle)
        center=min(152,max(88,desired))
        -- The stop distance is fixed in DIPs. On large beds, move the
        -- artboard within its margin so the bead stays clear of the face.
        shift=desired-center
    end
    local ground=164-12*abs(dy)-min(10,room)*dy*settle
    if backView then ground=ground-6*settle end
    -- The chest drops as weight transfers onto the support pair and
    -- rises at push-off. The pelvis trails it slightly, the head stays level.
    local cycle=4*pi*t
    local wave=run*2.7*cos(cycle+.42)
    local hips=run*2.6*cos(cycle-.09)
    local high=m.aim and max(0,min(1,(135-m.aim[2])/82)) or 0
    local press=reach*(2+8*high)
    local perspective=diagonal and .22 or .35
    local function project(p,v)
        return point(center+p[1]*dx+v*dy,ground+perspective*p[1]*dy-.35*v*dx+p[2])
    end
    local pose={dx=dx,dy=dy,center=center,shift=shift,drop=drop,yaw=yaw,ground=ground,legs={},run=run,
        phase=t,pulse=sin(now*.004),reach=reach,side=side}
    pose.hip=project(point(-33,-hipHeight-3*run-hips),0)
    pose.chest=project(point(30,-shoulderHeight-3*run-wave-press),0)
    pose.back=backView
    pose.front=frontView
    pose.diagonal=diagonal
    for _,s in ipairs({-1,1}) do
        for _,front in ipairs({false,true}) do
            local phase=t+(s==1 and 0 or .5)+(front and 0 or .5)
            local moving=front and s==side and reach>0
            local limb=leg(project,front,s,phase,run,front and press or 0,front and wave or hips,dy,perspective)
            if moving then
                -- The returned offset is already relative to the moving pet
                -- centre. Keep the short contact hold on the actual bead.
                local aim=tween(limb.foot,point(m.aim[1]-shift,m.aim[2]-drop),reach)
                aim[2]=aim[2]-13*lift*(1-reach)
                local bend=abs(dx)<.46 and -side*(dy>0 and 1 or -1) or (dx>0 and 1 or -1)
                local d=length(aim[1]-limb.root[1],aim[2]-limb.root[2])
                -- Slide the shoulder with the rib cage at full extension.
                -- A close target can be nearer than the difference in upper
                -- arm and forearm lengths. Fold the wrist for the last 12 units.
                if d>63 then
                    limb.root=tween(limb.root,aim,(d-63)/d)
                    d=63
                end
                local rx,ry=aim[1]-limb.root[1],aim[2]-limb.root[2]
                local ux,uy=0,1
                if d>.001 then ux,uy=rx/d,ry/d end
                local span=min(12,.55*d)
                local flex=bend*sqrt(max(0,144-span*span))
                local wrist=point(aim[1]-span*ux-flex*uy,aim[2]-span*uy+flex*ux)
                local elbow=hinge(limb.root,wrist,24,28,bend)
                limb.joint=tween(limb.joint,elbow,smooth(reach*2))
                limb.wrist=tween(limb.wrist,wrist,smooth(reach*2))
                limb.foot=aim
            end
            pose.legs[#pose.legs+1]=limb
        end
    end
    m.hunt=pose
    return abs(delta)>.005 or (not m.reduced and (not running and (run>0 or ready)))
end
return hunt
