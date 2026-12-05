-- Load a save by folder name from DF 53's title screen, in any of the worlds (DFHack's load-save.lua predates the
-- 53.x title screen). Run repeatedly: each call advances one step and prints the next action.
--   dfrun lua -f $PWD/tools/loadsave.lua "autosave 3" region1   (the path must be absolute)
local name, world = ...
if not name then qerror('usage: loadsave.lua FOLDER [WORLD]  (WORLD: the folder the world is listed as)') end
world = world or name
local gui = require('gui')
local scr = dfhack.gui.getDFViewscreen(true)
if not df.viewscreen_titlest:is_instance(scr) then
    print('done: not on the title screen (' .. dfhack.gui.getCurFocus(true)[1] .. ')')
    return
end
local sw, sh = dfhack.screen.getWindowSize()
local function click(x, y)
    local g = df.global.gps
    g.mouse_x, g.mouse_y = x, y
    g.precise_mouse_x = x * g.tile_pixel_x + g.tile_pixel_x // 2
    g.precise_mouse_y = y * g.tile_pixel_y + g.tile_pixel_y // 2
    df.global.enabler.tracking_on = 1
    gui.simulateInput(scr, '_MOUSE_L')
end
local top = sh < 60 and 25 or (sh // 2) + 3 -- first button row (as in dfhack/ci/test.lua)
if scr.mode == df.title_mode_type.Main or scr.mode == 0 then
    click(sw // 2, top) -- "Continue"
    print('step: continue')
elseif scr.mode == 2 then
    -- the worlds are listed like the saves; pick the one this save belongs to
    for i, h in ipairs(scr.savegame_header_world) do
        if h.filename_noext == world then
            click(sw // 2, top + 3 * i)
            print('step: world ' .. i)
            return
        end
    end
    qerror('no world listed as ' .. world)
elseif scr.mode == 3 then
    for i, h in ipairs(scr.savegame_header_game) do
        if h.filename_noext == name then
            click(sw // 2, top + 3 * i)
            print('step: loading ' .. name)
            return
        end
    end
    qerror('no save named ' .. name)
else
    print('waiting (title mode ' .. tostring(scr.mode) .. ')')
end
