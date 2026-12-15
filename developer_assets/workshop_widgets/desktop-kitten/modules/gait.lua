-- The outline follows the projected joint chain. Offset both sides of the
-- same centreline, then round the bends without drawing joint circles.
local abs, sqrt, sin, pi = math.abs, math.sqrt, math.sin, math.pi
local ink,fur,stripe,milk=0x523127,0xee984c,0xbc572a,0xfffbec
-- At the wrist the two sides of the leg continue around the mitten.
-- Keep the cream patch under the same outline, with an uninked cuff.
local function limb(c,l,dx)
    local a,b,p=l.root,l.joint,l.foot
    local h=l.ankle or b
    local color=l.near and fur or 0xc97841
    local tx,ty=p[1]-h[1],p[2]-h[2]
    local len=math.max(.01,sqrt(tx*tx+ty*ty))
    tx,ty=tx/len,ty/len
    local function offset(q,u,v,r)
        local x,y=v[1]-u[1],v[2]-u[2]
        local scale=r/math.max(1,sqrt(x*x+y*y))
        return q[1]-scale*y,q[2]+scale*x
    end
    local function edge(sign)
        local ax,ay=offset(a,a,b,(l.front and 10 or 14)*sign)
        local bx,by=offset(b,a,l.front and p or h,(l.front and 9 or 12)*sign)
        local px=p[1]-tx*5-ty*6.6*sign
        local py=p[2]-ty*5+tx*6.6*sign
        local blend=l.front and .23 or .11
        local mx=bx+(ax+px-2*bx)*blend
        local my=by+(ay+py-2*by)*blend
        local vx,vy=(px-ax)*.16,(py-ay)*.16
        local hx,hy=offset(h,b,p,8*sign)
        if l.front then hx,hy=px-6*tx,py-6*ty end
        return {ax,ay,mx-vx,my-vy,mx,my,mx+vx,my+vy,hx,hy,px,py}
    end
    local u,v=edge(1),edge(-1)
    local function toe(forward,side)
        local shift=-dx*math.max(0,ty)*(4.5-2*l.roll)
        return p[1]+tx*forward-ty*(side+shift),p[2]+ty*forward+tx*(side+shift)
    end
    local lx,ly=toe(4,11)
    local rx,ry=toe(4,-11)
    local cx,cy=toe(7,0)
    local pad1={u[11]+5*tx,u[12]+5*ty,lx,ly,cx,cy}
    local pad2={rx,ry,v[11]+5*tx,v[12]+5*ty,v[11],v[12]}
    local outline={{u[1],u[2]},
        {u[1]+(b[1]-a[1])*.35,u[2]+(b[2]-a[2])*.35,u[3],u[4],u[5],u[6]},
        {u[7],u[8],u[9],u[10],u[11],u[12]},pad1,pad2,
        {v[9],v[10],v[7],v[8],v[5],v[6]},
        {v[3],v[4],v[1]+(b[1]-a[1])*.35,v[2]+(b[2]-a[2])*.35,v[1],v[2]}}
    c.path(outline,color)
    c.path({{u[11],u[12]},pad1,pad2,{p[1]-8*tx,p[2]-8*ty,u[11],u[12]}},
        l.near and milk or 0xf5cea1)
    c.path(outline,nil,ink,1.9)
    if l.near and not l.front then
        local radius=14.5
        c.oval(a[1],a[2],radius,radius,color)
    end
    local x,y=toe(6,2.6)
    c.path({{x,y},{x-2*tx,y-2*ty}},nil,0xc38054,1.1)
end

local function tail(c,p)
    local x,y=p.hip[1]-14*p.dx,p.hip[2]+3
    local swing=5*p.pulse+4*sin(p.phase*2*pi)*p.run
    local reach=-49*p.dx+5*p.dy
    local rise=(44-9*p.run)*abs(p.dx)
    local function at(t)
        local a=t*2.25
        return {x+reach*sin(a)+swing*t*t,y+13*sin(a*1.5)-rise*t*t}
    end
    -- Sample both edges of the tail. Its stripes wrap to the tangent,
    -- including the white cap at the tip.
    local left,right={},{}
    for i=0,20 do
        local t=i/20
        local u,v,q=at(t-.01),at(t+.01),at(t)
        local dx,dy=v[1]-u[1],v[2]-u[2]
        local k=(6.8+1.8*t)/sqrt(dx*dx+dy*dy)
        left[i],right[i]={q[1]+dy*k,q[2]-dx*k},{q[1]-dy*k,q[2]+dx*k}
    end
    local tip=at(1)
    c.dot(tip[1],tip[2],9.6,ink)
    c.dot(tip[1],tip[2],8.55,0xfff3da)
    local function band(i,j,color)
        local poly={}
        for n=i,j do poly[#poly+1]=left[n] end
        for n=j,i,-1 do poly[#poly+1]=right[n] end
        c.path(poly,color)
    end
    band(0,20,fur)
    for _,i in ipairs({4,9,14}) do band(i,i+2,stripe) end
    band(17,20,0xfff3da)
    c.dot(tip[1],tip[2],8.45,0xfff3da)
    for _,edge in ipairs({left,right}) do
        local line={edge[0]}
        for i=1,20 do line[#line+1]=edge[i] end
        c.path(line,nil,ink,2.05)
    end
end

local function coat(c,p)
    local dx,dy=p.dx,p.dy
    local a,b=p.hip,p.chest
    local y=(a[2]+b[2])/2
    if p.front then
        local g=c.at(p.center,y)
        local w=32+10*abs(dx)
        g.oval(0,0,w,36,fur,ink,2.15)
        return
    end
    if p.back then
        -- A rear view needs the shoulder blades underneath the nape. The
        -- rump stays below it even while one foreleg reaches overhead.
        local x,y=p.hip[1],p.hip[2]
        local u,v=p.head[1]-x,p.head[2]+12-y
        local g=c.at(x,y)
        g.path({{u-21,v},{u-23,v+19,-35,-23,-35,0},
            {-35,33,35,33,35,0},{35,-23,u+23,v+19,u+21,v},
            {u+10,v-8,u-10,v-8,u-21,v}},fur,ink,2.1)
        g.path({{u-21,v+1},{u-15,v+17,u+15,v+17,u+21,v+1},
            {u+22,v+8},{u+14,v+24,u-14,v+24,u-22,v+8}},0xd64b3b,ink,1.5)
        for _,s in ipairs({1,-1}) do
            g.path({{s*24,-9},{s*18,-10,s*13,-8,s*9,-4},
                {s*14,-4,s*20,-3,s*24,-2}},stripe)
        end
        return
    end
    local s=dx>0 and -1 or 1
    local w=24*abs(dx)
    local f,h=b[2]-y,a[2]-y
    local g=c.at(p.center,y)
    if s<0 then g=g.mirror(0) end
    local back={{-w-30,f},{-w-31,f-26,-w-14,f-31,-w,f-31},
        {-w+12,f-31,w-13,h-34,w,h-34},{w+21,h-34,w+32,h-19,w+32,h},
        {w+32,h+19,w+20,h+31,w,h+30},{w-15,h+29,-w+12,f+31,-w,f+31},
        {-w-20,f+31,-w-30,f+19,-w-30,f}}
    g.path(back,fur,ink,2.25)
    if dy>-.36 then
        g.path({{-w-26,f+5},{-w-22,f-18,-w-5,f-20,-w+6,f-6},
            {-w+12,f+14,w-12,h+18,w-7,h+24},{w-13,h+28,-w+9,f+30,-w,f+30},
            {-w-15,f+30,-w-25,f+19,-w-26,f+5}},0xffefd3)
    end
    if dy<.68 then
        for i=1,3 do
            local x=(i-2)*(8+.32*w)+.24*w
            local top=-27+(h-f)*(i-2)*.21
            g.path({{x-4,top},{x-3,top+7,x,top+12,x+3,top+15},
                {x+1,top+9,x+5,top+2,x+4,top}},stripe)
        end
    end
    if dy>-.55 then
        local x=-w-5
        g.path({{x-21,f-13},{x-8,f-6,x+14,f-9,x+20,f-17},
            {x+20,f-10},{x+11,f-2,x-12,f,x-21,f-7}},0xcf4331,ink,1.7)
        g.oval(x-4,f-3,5.8,6,0xffbe36,ink,1.55)
        g.dot(x-5,f-5,1.6,milk)
    end
end

return function(c,p,actor)
    local function head()
        local center=p.head
        local scale=1.06
        draw.animation(actor,c.x+(center[1]-120*scale)*c.scale,c.y+(center[2]-100*scale)*c.scale,
            240*c.scale*scale,200*c.scale*scale,1)
    end
    c.oval(p.center,p.ground+4,42+25*abs(p.dx),7+11*abs(p.dy),0x241524,nil,nil,.16)
    local back=p.back
    -- Depth is independent of which paw is reaching. The far paw can
    -- disappear completely behind the chest as it crosses the silhouette.
    if abs(p.dx)>.24 then tail(c,p) end
    for _,l in ipairs(p.legs) do if not l.near then limb(c,l,p.dx) end end
    if back then
        for _,l in ipairs(p.legs) do if l.near then limb(c,l,p.dx) end end
        coat(c,p)
    else
        coat(c,p)
        for _,l in ipairs(p.legs) do if l.near then limb(c,l,p.dx) end end
        if p.front then
            local g=c.at(p.chest[1],p.chest[2])
            g.path({{-21,-13},{-29,1,-13,15,0,20},{14,15,29,0,21,-13}},0xffeed0)
            g.path({{-20,-10},{-8,-6,8,-6,20,-10},{20,-4},{5,1,-5,1,-20,-4}},
                0xd84b38,ink,1.6)
            g.oval(0,0,5.8,6.2,0xffba32,ink,1.6)
            g.dot(-1,-2,1.6,milk)
        end
    end
    head()
end
