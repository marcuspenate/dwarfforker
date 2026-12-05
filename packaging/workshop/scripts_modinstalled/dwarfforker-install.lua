-- Installs dwarfforker from its Steam Workshop mod: copies the plugin into DFHack's hack/plugins,
-- loads it and enables it.
--@ module = true
--[====[
dwarfforker-install
===================
DFHack only loads native plugins from its own hack/plugins folder, while a Workshop mod is
just files in Steam's workshop folder. DFHack loads every mod script as a module when it
starts, so this script runs by itself on the title screen. It copies the plugin from the mod
into hack/plugins (only if it is missing or different), loads it and enables it: while you are
subscribed, autosaves run in the background.

``disable dwarfforker`` turns it off until DF restarts. Unsubscribe to stop it for good.
Run ``dwarfforker-install`` to see what it did, or to try again.
]====]

local MOD_ID = 'dwarfforker'
local FILE = 'dwarfforker.plug.so'

-- persists while this file is unchanged (DFHack keeps script environments)
result = result or nil

local function read_file(path)
    local f = io.open(path, 'rb')
    if not f then return nil end
    local data = f:read('a')
    f:close()
    return data
end

local function write_file(path, data)
    local f, err = io.open(path, 'wb')
    if not f then return false, err end
    local ok, werr = f:write(data)
    local cok, cerr = f:close()
    if not ok then return false, werr end
    if not cok then return false, cerr end
    return true
end

local function read_manifest(path)
    local m = {}
    for line in (read_file(path) or ''):gmatch('[^\r\n]+') do
        local k, v = line:match('^%s*([%w_]+)%s*=%s*(.-)%s*$')
        if k then m[k] = v end
    end
    return m
end

local function mod_dir()
    local ok, path = pcall(function()
        return require('script-manager').getModSourcePath(MOD_ID)
    end)
    if ok and path then return (path:gsub('[/\\]+$', '')) end
    -- this file is <mod>/scripts_modinstalled/dwarfforker-install.lua
    local src = debug.getinfo(1, 'S').source:gsub('^@', '')
    return src:match('^(.*)[/\\]scripts_modinstalled[/\\]')
end

local function plugin_state()
    local out = dfhack.run_command_silent('plug', MOD_ID) or ''
    return out:match('\n%s*' .. MOD_ID .. '%s+(%a+)') or out:match('^%s*' .. MOD_ID .. '%s+(%a+)')
end

local function load_plugin()
    if plugin_state() ~= 'loaded' then
        dfhack.run_command_silent('load', MOD_ID)
    end
    return plugin_state() == 'loaded'
end

-- Puts data at dst without ever writing into the existing file: the loaded copy keeps its old
-- inode. The old file ends up as dst.old and is deleted.
local function replace_file(dst, data)
    local tmp, old = dst .. '.new', dst .. '.old'
    os.remove(old)
    local ok, err = write_file(tmp, data)
    if not ok then
        os.remove(tmp)
        return false, ('cannot write %s: %s'):format(tmp, err)
    end
    local had_old = dfhack.filesystem.exists(dst)
    if had_old then
        local rok, rerr = os.rename(dst, old)
        if not rok then
            os.remove(tmp)
            return false, ('cannot move the old %s aside: %s'):format(dst, rerr)
        end
    end
    local rok, rerr = os.rename(tmp, dst)
    if not rok then
        if had_old then os.rename(old, dst) end
        os.remove(tmp)
        return false, ('cannot put the new plugin in place: %s'):format(rerr)
    end
    os.remove(old)
    return true
end

-- Enables the plugin. Its own answer says whether this system can run background saves.
local function enable()
    local out = dfhack.run_command_silent('enable', MOD_ID) or ''
    out = out:gsub('^dwarfforker: ', ''):gsub('%s+$', '')
    if out:find("can't run background saves") then
        return 'unsupported', out
    end
    return 'ok', out
end

local function install()
    if dfhack.getOSType() ~= 'linux' then
        return 'other-os', 'dwarfforker only works on Linux; it does nothing on this system.'
    end
    local dir = mod_dir()
    if not dir then return 'error', 'cannot find the dwarfforker mod folder.' end
    local manifest = read_manifest(dir .. '/plugin/manifest.txt')
    local version = manifest.version or '?'
    local have = dfhack.getDFHackVersion()
    if manifest.dfhack ~= have then
        return 'mismatch', ('dwarfforker %s is built for DFHack %s, but this is DFHack %s. Saves ' ..
            'stay normal until dwarfforker is updated for this version.')
            :format(version, manifest.dfhack or '?', have)
    end
    local src = ('%s/plugin/linux64/%s'):format(dir, FILE)
    local data = read_file(src)
    if not data then return 'error', ('the mod is missing %s.'):format(src) end
    local dst = ('%s/plugins/%s'):format((tostring(dfhack.getHackPath()):gsub('[/\\]+$', '')), FILE)

    if read_file(dst) ~= data then
        local was_loaded = plugin_state() == 'loaded'
        if was_loaded and dfhack.isWorldLoaded() then
            return 'error', 'a different dwarfforker is running; run dwarfforker-install again on the title screen.'
        end
        local ok, err = replace_file(dst, data)
        if not ok then return 'error', err end
        if was_loaded then
            dfhack.run_command_silent('unload', MOD_ID)
            if plugin_state() == 'loaded' then
                return 'restart', ('dwarfforker %s is installed. Restart Dwarf Fortress to switch to it.')
                    :format(version)
            end
        end
    end
    if not load_plugin() then
        return 'error', ('dwarfforker %s is in %s but did not load; see the DFHack console.')
            :format(version, dst)
    end
    local state, msg = enable()
    return state, ('dwarfforker %s: %s'):format(version, msg)
end

local function run()
    local ok, state, msg = pcall(install)
    if not ok then state, msg = 'error', tostring(state) end
    result = {state=state, message=msg}
    if state == 'ok' or state == 'other-os' then
        print('dwarfforker-install: ' .. msg)
    else
        dfhack.printerr('dwarfforker-install: ' .. msg)
    end
    return result
end

if dfhack_flags.module then
    -- DFHack's startup scan; wait one frame so the work happens outside its state-change handling
    if not dfhack.isWorldLoaded() then
        dfhack.timeout(1, 'frames', run)
    end
    return
end

run()
