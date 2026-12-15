-- The pursuit solver places paws in screen space. Feed the joints to a
-- skinned Rive body, with one update after all inputs have been assigned.
local abs,sin,atan,pi=math.abs,math.sin,math.atan,math.pi
local body=assert(animation.create(resource.rive("stride"),{
    artboard="Stride",stateMachine="Follow",width=360,height=300,
}))
local gait={}
local function angle(a,b)
    return atan(a[1]-b[1],b[2]-a[2])
end

function gait.pose(p)
    local mirrored=p.dx>0
    local sign=mirrored and -1 or 1
    local origin=mirrored and 240 or 0
    local function x(v) return origin+v*sign end
    local function joint(data,name,position,a)
        data[name.."X"]=x(position[1])
        data[name.."Y"]=position[2]
        data[name.."A"]=a*sign
    end
    local showFore=not p.back or abs(p.dx)>.59
    local front={fFar=not p.front and showFore and 1 or 0,
        fNear=p.front and 1 or 0, FFar=showFore and 1 or 0}
    local rear={hFar=1,HFar=1}
    for _,leg in ipairs(p.legs) do
        local near=leg.side*sign>0
        local name=leg.front and (near and "F" or "f") or (near and "H" or "h")
        local data=leg.front and front or rear
        local pins={leg.root,leg.joint,leg.ankle or leg.foot,leg.ankle and leg.foot}
        for i,pos in ipairs(pins) do
            local prev,nextPos=pins[i-1],pins[i+1]
            local a
            if prev and nextPos then
                a=angle(prev,nextPos)
            elseif nextPos then
                a=angle(pos,nextPos)*.55
            else
                a=angle(prev,pos)*(.12+((leg.front and leg.side==p.side) and .78*p.reach or 0))
            end
            joint(data,name..(i-1),pos,a)
        end
    end
    local dx=abs(p.dx)
    local tilt=atan(p.hip[2]-p.chest[2],math.max(38,49*dx))
    local trunk={mirror=sign,origin=origin,bodyV=p.back and 0 or 1,bodyW=.60+.40*dx,
        bibV=p.front and 1 or 0,bibW=.86,backV=p.back and 1 or 0,backW=.99+.15*dx,
        tailVisible=(dx>.30 or p.back) and 1 or 0,tailX=x(p.hip[1])+14*dx,tailY=p.hip[2]+4}
    joint(trunk,"body",{p.center,(p.hip[2]+p.chest[2])*.5},tilt*sign*dx)
    joint(trunk,"bib",p.chest,0)
    joint(trunk,"back",{p.center-16*p.dx,p.hip[2]-4},0)
    local flick=.20*p.pulse+.1*p.run*sin(2*pi*p.phase)
    trunk.t0=.37
    trunk.t1=-.14
    trunk.t2=-.5
    trunk.t3=-.57
    trunk.t4=-.5+.22*p.run
    trunk.t5=-.40+flick
    trunk.t6=-.23+flick
    if p.back then
        trunk.tailX=x(p.hip[1])+13
        trunk.tailY=p.hip[2]+2
        trunk.t0=.78
        trunk.t1=-.25
        trunk.t2=-.38
        trunk.t3=-.48
        trunk.t4=-.50
        trunk.t5=-.43+flick
    end
    assert(body:set(front))
    assert(body:set(rear))
    assert(body:set(trunk))
    assert(body:advance(0))
end

function gait.draw(c,p,actor)
    c.oval(p.center,p.ground+5,42+25*abs(p.dx),7+11*abs(p.dy),0x241524,nil,nil,.16)
    local function head()
        local scale=p.back and .9 or .99
        draw.animation(actor,c.x+(p.head[1]-120*scale)*c.scale,c.y+(p.head[2]-100*scale)*c.scale,
            240*c.scale*scale,200*c.scale*scale,1)
    end
    draw.animation(body,c.x,c.y,240*c.scale,200*c.scale,1)
    head()
end
return gait
