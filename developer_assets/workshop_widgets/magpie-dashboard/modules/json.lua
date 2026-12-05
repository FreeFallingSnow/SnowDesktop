-- Bounded, strict JSON decoder. Null remains distinct from absent fields and
-- zero balances; arrays retain their indexes when a value is unavailable.
local M={null={}}
function M.parser(text)
    if type(text)~="string" or #text>512*1024 then error("invalid JSON size") end
    local pos,len=1,#text
    local function skip() local _,e=text:find("^[ \t\r\n]*",pos);pos=(e or pos-1)+1 end
    local function fail() error("invalid JSON at "..tostring(pos)) end
    local function hex()
        local s=text:sub(pos,pos+3)
        if #s~=4 or not s:match("^%x%x%x%x$") then fail() end
        pos=pos+4;return tonumber(s,16)
    end
    local function chars(code)
        if code<=127 then return string.char(code) end
        if code<=2047 then return string.char(192+math.floor(code/64),128+code%64) end
        if code<=65535 then return string.char(224+math.floor(code/4096),128+math.floor(code/64)%64,128+code%64) end
        return string.char(240+math.floor(code/262144),128+math.floor(code/4096)%64,128+math.floor(code/64)%64,128+code%64)
    end
    local escapes={['"']='"',['\\']='\\',['/']='/',b='\b',f='\f',n='\n',r='\r',t='\t'}
    local function str()
        pos=pos+1;local out={};local start=pos
        while pos<=len do
            local nextByte=text:find('[%"\\%z\1-\31]',pos)
            if not nextByte then fail() end
            pos=nextByte
            local byte=text:byte(pos)
            if byte==34 then out[#out+1]=text:sub(start,pos-1);pos=pos+1;return table.concat(out) end
            if byte<32 then fail() end
            if byte==92 then
                out[#out+1]=text:sub(start,pos-1);pos=pos+1
                local e=text:sub(pos,pos);pos=pos+1
                if e=="u" then
                    local code=hex()
                    if code>=0xD800 and code<=0xDBFF then
                        if text:sub(pos,pos+1)~="\\u" then fail() end
                        pos=pos+2;local low=hex()
                        if low<0xDC00 or low>0xDFFF then fail() end
                        code=0x10000+(code-0xD800)*1024+low-0xDC00
                    elseif code>=0xDC00 and code<=0xDFFF then fail() end
                    out[#out+1]=chars(code)
                elseif escapes[e] then out[#out+1]=escapes[e] else fail() end
                start=pos
            else pos=pos+1 end
        end
        fail()
    end
    local stack = {}
    local function readValue()
        skip()
        local c = text:sub(pos, pos)
        if c=='"' then return str() end
        if c=="{" or c=="[" then
            if #stack >= 32 then fail() end
            local values = {}
            stack[#stack + 1] = { values = values, close = c == "{" and "}" or "]", state = "first" }
            pos = pos + 1
            return values
        end
        if c == "t" and text:sub(pos, pos + 3) == "true" then
            pos = pos + 4
            return true
        elseif c == "f" and text:sub(pos, pos + 4) == "false" then
            pos = pos + 5
            return false
        elseif c == "n" and text:sub(pos, pos + 3) == "null" then
            pos = pos + 4
            return M.null
        end
        local start = pos
        local integer, nextPos = text:match("^(%-?%d+)()", pos)
        if not integer or integer:match("^%-?0%d") then fail() end
        pos = nextPos
        if text:sub(pos, pos) == "." then
            pos = text:match("^%.%d+()", pos) or fail()
        end
        if text:sub(pos, pos):match("[eE]") then
            pos = text:match("^[eE][+-]?%d+()", pos) or fail()
        end
        local n = tonumber(text:sub(start, pos - 1))
        if not n or n ~= n or n == math.huge or n == -math.huge then fail() end
        return n
    end

    local root, started
    return function(steps)
        for _ = 1, steps do
            local frame = stack[#stack]
            if not started then
                root, started = readValue(), true
            elseif not frame then
                skip()
                if pos <= len then fail() end
                return true, root
            else
                skip()
                local c = text:sub(pos, pos)
                if c == frame.close and frame.state ~= "item" then
                    stack[#stack] = nil
                    pos = pos + 1
                elseif frame.state == "after" then
                    if c ~= "," then fail() end
                    frame.state = "item"
                    pos = pos + 1
                else
                    local key = #frame.values + 1
                    if frame.close == "}" then
                        if c ~= '"' then fail() end
                        key = str()
                        skip()
                        if text:sub(pos, pos) ~= ":" then fail() end
                        pos = pos + 1
                    end
                    frame.state = "after"
                    frame.values[key] = readValue()
                end
            end
        end
        return false
    end
end
return M
