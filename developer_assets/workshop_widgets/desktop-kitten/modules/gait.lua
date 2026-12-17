-- One Rive state machine draws the entire moving kitten. Pose all joints
-- before advancing it, so changing view never exposes a previous frame.
local abs,sin,atan,pi=math.abs,math.sin,math.atan,math.pi
local body=assert(animation.create(resource.rive("stride"),{
    artboard="Stride",stateMachine="Follow",width=360,height=300,
}))
local gait={}
local function angle(a,b)
    return atan(a[1]-b[1],b[2]-a[2])
end

function gait.pose(p)
    local axial=p.front or p.back
    local mirrored=not axial and p.dx>0
    local sign=mirrored and -1 or 1
    local origin=mirrored and 240 or 0
    local function joint(data,name,position,a)
        data[name.."X"]=origin+position[1]*sign
        data[name.."Y"]=position[2]
        data[name.."A"]=a*sign
    end
    -- The view perpendicular to the spine has the full projected stride.
    -- At either end of the spine foreshorten the far pair under the ribs.
    local neck={p.center-sign*36,p.chest[2]+4}
    local hip={p.center+sign*34,p.hip[2]+3}
    local head={neck[1]-sign*(17-8*p.reach),neck[2]-41+3*p.reach}
    local diagonal=p.diagonal
    if diagonal then
        -- Keep the shoulder and pelvis over the two pairs of paws,
        -- foreshortening the rib cage as the cat turns away.
        local span=25+14*(abs(p.dx)-.707)
        neck[1],hip[1]=p.center-sign*span,p.center+sign*span
        head={neck[1]-sign*(13-6*p.reach),neck[2]-42+3*p.reach}
    elseif axial then
        local direction=p.back and -1 or 1
        local cx=p.center+direction*p.dx*7
        local shoulderY=(p.front and p.chest[2] or p.hip[2])+4
        neck={cx,shoulderY-4}
        hip={cx,shoulderY+6}
        head={cx+p.dx*9,shoulderY-41}
    end
    head[2]=math.max(50,head[2])
    local front,rear={fBehind=0,FBehind=0},{}
    local width={19,15,13,12}
    local vertical={0,21,40,56}
    for _,leg in ipairs(p.legs) do
        local near=leg.side*sign*(axial and -1 or 1)>0
        local name=leg.front and (near and "F" or "f") or (near and "H" or "h")
        local data=leg.front and front or rear
        local pins={leg.root,leg.joint,leg.wrist,leg.foot}
        if not leg.front then
            rear[name.."Pad"]=p.back and math.max(0,math.min(1,(leg.lift-.38)*2.3)) or 0
        end
        local toward=leg.front==p.front
        local reaching=leg.front and leg.side==p.side and p.reach>0
        if p.back and leg.front then
            -- At the peak the extended foreleg is wholly occluded by the
            -- back and head. Do not project it above the ears.
            front[name.."Behind"]=reaching and math.max(0,1-3*p.reach) or 1
        end
        if axial then
            local lateral=leg.side*(p.back and -1 or 1)
            local anchor=neck[1]
            local y=p.front and neck[2]+8 or hip[2]-4
            for i,pin in ipairs(pins) do
                local separation=toward and width[i] or width[i]*(i<3 and .55 or .74)
                local ideal=anchor+lateral*separation
                local depth=toward and (i-1)*.21 or math.max(0,i-2)*.29
                local swing=leg.travel*p.dx
                local ax=ideal+math.max(-18,math.min(18,(pin[1]-ideal-swing)*depth))+swing*(i-1)/3
                local ay=y+vertical[i]
                local delta=math.max(-12,math.min(14,pin[2]-ay))
                ay=ay+delta*(i-1)/3
                if not toward then ay=ay-math.max(0,i-2)*3 end
                if i==4 and not reaching then ay=pin[2] end
                if p.front and p.reach>0 then
                    -- Both limbs share weight transfer, with the supporting
                    -- wrist kept out of the path of the paw in the air.
                    ax=ax+(ideal-ax)*p.reach
                end
                if reaching then
                    local pull=p.reach*(i-1)/3
                    ax=ax+(pin[1]-ax)*pull
                    ay=ay+(pin[2]-ay)*pull
                end
                pins[i]={ax,ay}
            end
        else
            local anchor=leg.front and neck or hip
            local base=anchor[1]+(diagonal and leg.side*p.dy*8 or (leg.front and 5 or 2)*sign)
            local h=anchor[2]+(near and 1 or -4)
            pins[1]={base,h}
            -- The shoulder blade slides a little while the upper arm folds
            -- against the chest. Keep the belly side of the thigh supported.
            local pull=leg.front and .44 or .33
            if reaching then pull=pull+(.93-pull)*p.reach end
            local joint=pins[2]
            local offset=leg.front and 0 or -1
            pins[2]={base+offset*sign+(joint[1]-base)*pull,
                h+21+(joint[2]-h-21)*pull}
            if not reaching then
                local middle=(pins[2][1]+pins[4][1])*.5
                pins[3]={middle+(pins[3][1]-middle)*.74,pins[3][2]}
                if diagonal then
                    -- Foreshortening also applies to the shin. When the far
                    -- paw lifts, keep the hock from folding over the knee.
                    local length=pins[4][2]-h
                    local knee=leg.front and .39 or .34
                    local ankle=leg.front and .77 or .66
                    pins[2][2]=h+length*knee
                    pins[3][2]=h+length*ankle
                end
            end
        end
        for i,pos in ipairs(pins) do
            local a=0
            if i==2 or i==3 then
                a=angle(pins[i-1],pins[i+1])*(axial and .35 or .72)
            elseif i==4 then
                a=axial and 0 or -sign*leg.roll*leg.lift*.38
                if leg.front and leg.side==p.side then a=a+angle(leg.wrist,pos)*.82*p.reach end
            end
            joint(data,name..(i-1),pos,a)
        end
    end
    local trunk={mirror=sign,origin=origin,profile=(axial or diagonal) and 0 or 1,
        approaching=diagonal and p.dy>0 and 1 or 0,receding=diagonal and p.dy<0 and 1 or 0,
        toward=p.front and 1 or 0,away=p.back and 1 or 0}
    local flick=.12*p.pulse*(1-p.run)+.10*p.run*sin(2*pi*p.phase)
    p.head,p.chest,p.hip=head,neck,hip
    joint(trunk,"head",head,-.13*sign*p.reach)
    joint(trunk,"neck",neck,0)
    joint(trunk,"hip",hip,0)
    local x,y=hip[1],hip[2]
    if p.back then
        joint(trunk,"tail",{x+13,y-32},flick*.22)
        joint(trunk,"tip",{head[1]+24+21*flick,head[2]-6},flick)
    elseif diagonal then
        joint(trunk,"tail",{x+(30-6*p.reach)*sign,y-31},flick*.55)
        joint(trunk,"tip",{x+(16+23*flick-8*p.reach)*sign,y-58},flick)
    else
        joint(trunk,"tail",{x+(29-8*p.reach)*sign,y-30},flick*.6)
        joint(trunk,"tip",{x+(25+27*flick-9*p.reach)*sign,y-63},flick)
    end
    assert(body:set(front))
    assert(body:set(rear))
    assert(body:set(trunk))
    assert(body:advance(0))
end

function gait.draw(c,p)
    c.oval(p.center,p.ground+5,40+30*abs(p.dx),6+10*abs(p.dy),0x241524,nil,nil,.16)
    draw.animation(body,c.x,c.y,240*c.scale,200*c.scale,1)
end
return gait
