local kitten = module.require("modules/kitten.lua")
local ink, plush, lining = 0x4A2C33, 0x63D4BE, 0x29777D
local cream, thread = 0xFFF5D9, 0xA0EED3

local function cushion(c)
    -- Soft bolster, tucked seams and a shallow dip below the kitten.
    local seam = {
        {10,117},{13,94,46,109,70,126},{88,136,133,136,158,114},
        {173,101,189,108,191,119},{197,152,153,168,101,168},
        {47,168,2,150,10,117},
    }
    c.path(seam,plush,ink,3.5)
    c.path({{11,122},{12,150,71,159,110,155},{151,153,185,142,190,119},
        {196,149,151,166,103,166},{61,166,10,155,11,122}},0x359E98)
    c.path({{17,114},{31,100,62,129,77,132},{47,132,31,110,17,114}},thread)
    c.path({{100,137},{159,133,166,96,186,116},{172,108,162,142,100,137}},thread)
    c.path({{15,129},{39,158,162,162,185,127}},nil,lining,2.3)
    for _, s in ipairs({-1,1}) do
        local x = 100 + s*59
        c.path({{x,143},{x-s*6,148,x-s*5,159}},nil,lining,2)
        c.path({{x+s*4,143},{x,152,x+s,157}},nil,thread,2)
        c.path({{x+s*19,133},{x+s*12,138,x+s*17,149}},nil,lining,1.8)
    end
    local badge = c.at(125,149,0.7)
    badge.path({{-17,0},{-9,-11,4,-10,11,-3},{20,-9},{20,7},{11,2},
        {4,11,-9,9,-17,0}}, 0xFFCF68, ink, 3)
    badge.dot(-8,-1,2.3,ink)
    badge.path({{2,-5},{6,-1,3,5}},nil,0xDF8636,2.3)
end

return function(c, model)
    c.oval(100,162,76,10,0x271F32,nil,nil,0.18)
    c.oval(100,113,89,41,plush,ink,3.7)
    c.oval(100,112,81,32,thread)
    c.oval(100,116,79,30,lining,ink,2.8)
    c.oval(100,120,73,25,0xE3C7A4)
    c.oval(101,116,66,19,cream)
    if model.away then
        c.path({{49,119},{74,105,130,105,152,119}},nil,0xEBD8B4,2)
        c.path({{68,119},{74,124,80,125},{94,120}},nil,0xEBD8B4,2)
        for _,x in ipairs({81,120}) do c.oval(x,115,3.2,1.6,0xDFC2A1) end
    else
        c.oval(99,126,62,12,0x845342,nil,nil,0.30)
        kitten.draw(kitten.surface(c,model),model)
    end
    cushion(c)
end
