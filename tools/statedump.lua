-- Dump DF's top-level state (scalars, container sizes) a few levels deep, to compare what a
-- normal save and a background save change in the game's memory.
--   dfrun lua -f $PWD/tools/statedump.lua OUT.txt [DEPTH]
local out_path, depth = ...
depth = tonumber(depth) or 4
local lines, seen = {}, {}

local function walk(path, v, d)
    local t = type(v)
    if t ~= 'userdata' then
        lines[#lines + 1] = path .. ' = ' .. tostring(v)
        return
    end
    local ok, kind = pcall(function() return v._kind end)
    if not ok then return end
    if kind == 'container' then
        lines[#lines + 1] = path .. ' #' .. #v
        return
    elseif kind == 'bitfield' then
        lines[#lines + 1] = path .. ' = ' .. tostring(v.whole)
        return
    elseif kind == 'primitive' then
        local pok, val = pcall(function() return v.value end)
        lines[#lines + 1] = path .. ' = ' .. (pok and tostring(val) or '?')
        return
    end
    if d <= 0 then return end
    local key = tostring(v) -- "<type: 0xADDRESS>"
    if seen[key] then return end
    seen[key] = true
    local fok = pcall(function()
        for k, f in pairs(v) do walk(path .. '.' .. tostring(k), f, d - 1) end
    end)
    if not fok then lines[#lines + 1] = path .. ' (unreadable)' end
end

for _, name in ipairs{'game', 'plotinfo', 'world', 'cur_year', 'cur_year_tick', 'cur_season', 'cur_season_tick'} do
    walk(name, df.global[name], depth)
end
local f = assert(io.open(out_path, 'w'))
f:write(table.concat(lines, '\n'), '\n')
f:close()
print(('%d values -> %s'):format(#lines, out_path))
