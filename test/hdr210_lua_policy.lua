-- Synthetic mpv property callbacks. The real hdr210.lua and menu.json
-- are loaded above by the runner; this does not emulate actual GPU output.
local auto = 'let madVR decide'
local passthrough = 'passthrough HDR to display'
local shader = 'tone map HDR using pixel shaders'
local lut = 'tone map HDR using external 3DLUT'
local function noop() end

local function fixture(params)
    local observers, hooks, events, timers, scripts = {}, {}, {}, {}, {}
    local profile = params.profile or 0
    local api, vo = params.api or 'vulkan', params.vo or 'gpu-next'
    local saved = {
        mapping_mode = params.mode or 'madvr',
        ['hdr.mode'] = params.policy or auto,
        ['hdr.output'] = params.hdr == true,
    }
    local source = {
        w = 1920, h = 1080,
        gamma = params.sdr and 'gamma2.2' or 'pq',
        primaries = params.sdr and 'bt.709' or 'bt.2020',
        colormatrix = params.sdr and 'bt.709' or profile == 5 and 'dolbyvision' or 'bt.2020-ncl',
        ['chroma-location'] = 'mpeg2/4/h264',
        pixelformat = api == 'd3d11' and 'd3d11' or 'yuv420p10',
        ['hw-pixelformat'] = api == 'd3d11' and 'p010' or nil,
    }
    if params.unsupported then source.pixelformat = 'yuv420p' end
    local value = {
        platform = params.platform or (api == 'd3d11' and 'windows' or 'linux'),
        ['gpu-api'] = api,
        ['current-vo'] = vo, vo = vo, ['options/hdr210-signal'] = params.h3 == false and nil or 'legacy',
        ['video-dec-params'] = source, ['current-tracks/video/dolby-vision-profile'] = profile,
        ['video-frame-info/dolby-vision-bl-parsed-metadata'] = params.has_rpu,
        ['hdr210-output'] = params.out or {['hdr10-capable'] = params.cap == true},
    }
    if params.h3 == false then value['options/hdr210-signal'] = nil end
    local state = {value = value, add = 0, remove = 0, requests = 0}
    local function get(key, fallback)
        if value[key] ~= nil then return value[key] end
        return fallback
    end
    local function set(key, next)
        value[key] = next
        if key == 'hdr210-signal' then
            value['options/hdr210-signal'] = next
            state.requests = state.requests + 1
        end
        return true
    end
    local fake = {
        get_property_native = get, get_property = get, get_property_number = get, get_property_bool = get,
        set_property_native = set, set_property = set, set_property_number = set, set_property_bool = set,
        find_config_file = function(key)
            return ({
                ['hdr210/menu.json'] = schema_path,
                ['hdr210/remote/hdr210_profiles.lua'] = '/mock/profiles',
                ['hdr210/remote/hdr210_remote.lua'] = '/mock/remote',
            })[key]
        end,
        get_opt = function(key)
            if params.ref and key == 'hdr210-reference-output' then return 'yes' end
        end,
        commandv = function(command, op, arg)
            if command == 'vf' and op == 'add' then
                if params.init_failed then return nil, 'test init rejection' end
                state.filter, state.add = arg, state.add + 1
            elseif command == 'vf' and op == 'remove' then
                state.filter, state.remove = nil, state.remove + 1
            end
            return true
        end,
        msg = {info = noop, warn = noop, error = noop, verbose = noop, debug = noop}, get_time = function() return 1 end,
        add_hook = function(key, _, fn) hooks[key] = fn end,
        observe_property = function(key, _, fn) observers[key] = fn end,
        add_periodic_timer = function(_, fn) timers[#timers + 1] = fn end,
        register_event = function(key, fn) events[key] = events[key] or {}; table.insert(events[key], fn) end,
        register_script_message = function(key, fn) scripts[key] = fn end,
        add_key_binding = noop, set_key_bindings = noop, osd_message = noop,
    }
    package.loaded['mp'] = fake
    package.loaded['mp.input'] = {}
    package.loaded['mp.utils'] = {getpid = function() return 1 end, parse_json = function() return schema end}
    local real_load, real_do = loadfile, dofile
    loadfile = function(path, ...)
        if path ~= '/mock/profiles' then return real_load(path, ...) end
        return function()
            return {
                load = function() return saved end,
                current = function() return {id = 'test', default_peak = 400} end,
                list = function() return {} end,
                remote_options = function() return false, 0 end,
                save = function(changes)
                    for key, v in pairs(changes) do saved[key] = v end
                    return saved
                end,
            }
        end
    end
    dofile = function(path, ...)
        if path ~= '/mock/remote' then return real_do(path, ...) end
        return function(handler)
            state.remote = handler
            return {update = noop}
        end
    end
    local ok, err = pcall(real_do, script)
    loadfile, dofile = real_load, real_do
    assert(ok, err)
    if params.preload then hooks.on_preloaded() end
    observers['video-dec-params']()
    function state.status()
        return assert(value['user-data/hdr210'], 'no published state')
    end
    function state.signal()
        return value['options/hdr210-signal']
    end
    function state.tick(out)
        value['hdr210-output'] = out
        for _, fn in ipairs(timers) do fn() end
        return state.status()
    end
    function state.stop()
        for _, fn in ipairs(events['end-file']) do fn() end
        return state.status()
    end
    state.set = scripts.set
    return state
end

local function reply(path, args)
    args = args or {}
    local pq = path == 'mapped-hdr10' or path == 'passthrough'
    return {
        ['processing-path'] = path,
        ['view-mode'] = args.split and 'split' or path == 'passthrough' and path or
            path == 'native' and path or 'hdr210',
        mapped = path == 'mapped-hdr10' or path == 'mapped-sdr',
        ['hdr10-capable'] = args.cap == true,
        ['hdr-requested'] = args.sdr ~= true,
        ['swapchain-bpc'] = args.bits or (pq and 10 or 8),
        ['swapchain-transfer'] = args.transfer or (pq and 'pq' or 'gamma2.2'),
        ['swapchain-primaries'] = args.primaries or (pq and 'bt.2020' or 'bt.709'),
        ['signal-fallback'] = args.reason or '',
    }
end

local function expect_hdr_status(q, out, expected)
    q.tick(out)
    local status, snapshot = q.remote({action='snapshot'})
    assert(status == 200)
    local matches = 0
    for _, field in ipairs(snapshot.fields) do
        if field.key == 'hdr.mode' or field.key == 'hdr.output' then
            assert(field.effect == expected, field.key .. ': expected ' .. expected ..
                ', got ' .. tostring(field.effect))
            matches = matches + 1
        end
    end
    assert(matches == 2)
end

local count = 0
local function check(name, params, expected)
    local q = fixture(params)
    local active = q.status()
    assert(q.signal() == expected[1], name .. ': signal ' .. tostring(q.signal()))
    assert(active.hdr_path == expected[2], name .. ': path ' .. tostring(active.hdr_path))
    assert((q.filter ~= nil) == expected[3], name .. ': configured filter')
    if expected[4] then
        assert(q.filter:find('linear%-output=yes'), name .. ': no mapped HDR carrier requested')
        assert(q.filter:find('target%-gamut=bt2020'), name .. ': mapping gamut')
    elseif q.filter then
        assert(not q.filter:find('linear%-output=yes'), name .. ': unexpected mapped HDR carrier')
    end
    if expected[5] then assert(q.filter:find('compare=yes'), name .. ': filter split missing') end
    count = count + 1
    return q
end

check('mpv native', {mode='mpv', cap=true}, {'legacy', 'native', false})
check('shader SDR', {policy=shader, hdr=false, cap=true}, {'sdr', 'pending', true})
check('shader HDR from unnegotiated initial screen', {policy=shader, hdr=true}, {'hdr10', 'pending', true, true})
check('auto HDR-capable never bypasses mapping', {cap=true, preload=true}, {'hdr10', 'pending', true, true})
local q = check('auto HDR-unavailable negotiates instead of assuming', {}, {'hdr10', 'pending', true, true})
check('auto HDR is mapped even with prior HDR frames', {out=reply('mapped-hdr10')},
    {'hdr10', 'mapped-hdr10', true, true})
check('auto split', {mode='split'}, {'hdr10', 'pending', true, true, true})
check('explicit raw pass even if WSI unknown', {policy=passthrough}, {'passthrough', 'pending', false})
check('explicit raw HDR accepted', {policy=passthrough, out=reply('passthrough')},
    {'passthrough', 'passthrough', false})
check('explicit raw HDR fallback is native', {policy=passthrough, out=reply('native', {reason='swapchain-hdr10-rejected'})},
    {'passthrough', 'native', false})
check('split cannot be raw pass', {policy=passthrough, mode='split', out=reply('mapped-hdr10', {split=true})},
    {'hdr10', 'mapped-hdr10', true, true, true})
check('P5 auto stays mapped', {profile=5}, {'hdr10', 'pending', true, true})
check('P5 is never raw pass', {profile=5, policy=passthrough}, {'hdr10', 'pending', true, true})
check('P7 stays native even without EL during seek', {profile=7}, {'legacy', 'native', false})
check('P8 RPU stays native', {profile=8, has_rpu=true}, {'legacy', 'native', false})
check('Undeclared parsed RPU stays native', {has_rpu=true}, {'legacy', 'native', false})
check('P8 base fallback', {profile=8, policy=passthrough}, {'sdr', 'pending', true})
check('external LUT unavailable', {policy=lut, cap=true}, {'sdr', 'native', false})
check('incompatible decoder', {unsupported=true}, {'sdr', 'native', false})
check('unconfigured OpenGL texture', {vo='libmpv', cap=true}, {'legacy', 'native', false})
check('SDR input not mapped', {sdr=true, cap=true}, {'legacy', 'native', false})
check('no managed output option', {h3=false}, {nil, 'mapped-sdr', true})
check('filter init failure not advertised', {policy=shader, hdr=true, init_failed=true}, {'sdr', 'native', false})
check('Windows auto preserves raw path', {api='d3d11', cap=true, preload=true}, {'passthrough', 'passthrough', false})
check('Windows shader HDR', {api='d3d11', cap=true, policy=shader, hdr=true}, {'hdr10', 'mapped-hdr10', true, true})
check('Windows SDR reference', {api='d3d11', ref=true, cap=true, policy=shader, hdr=true},
    {'legacy', 'sdr-reference', true})

-- Use the status token consumed by existing Windows portable menus on both
-- backends. The Linux contract is checked separately below.
for _, api in ipairs({'d3d11', 'vulkan'}) do
    local win = fixture({platform='windows', api=api, cap=true, policy=shader, hdr=true})
    expect_hdr_status(win, reply('native', {reason='waiting-for-linear-frame'}), 'pending')
    expect_hdr_status(win, reply('mapped-sdr', {reason='swapchain-hdr10-rejected'}), 'unavailable')
    expect_hdr_status(win, reply('mapped-hdr10', {cap=true}), 'applied')
end

assert(q.tick(reply('mapped-sdr', {reason='swapchain-hdr10-rejected'})).hdr_path == 'mapped-sdr')
assert(q.status().hdr_requested_path == 'mapped-hdr10')
assert(q.status().hdr_fallback:find('rejected HDR10'))
assert(q.tick(reply('mapped-hdr10', {bits=8})).hdr_path == 'pending')
assert(q.tick(reply('mapped-hdr10', {primaries='bt.709'})).hdr_path == 'pending')
assert(q.tick(reply('mapped-hdr10', {sdr=true})).hdr_path == 'pending') -- stale request
assert(q.tick(reply('mapped-hdr10', {transfer='gamma2.2'})).hdr_path == 'pending')
assert(q.tick(reply('native', {reason='waiting-for-mapped-frame'})).hdr_path == 'pending')
local unknown = reply('mapped-sdr', {bits=16, reason='swapchain-hdr10-rejected'})
unknown['swapchain-transfer'], unknown['swapchain-primaries'] = nil, nil
assert(q.tick(unknown).hdr_path == 'unconfirmed')
assert(q.status().status:find('actual output signal unconfirmed'))
assert(q.status().hdr_fallback:find('rejected HDR10'))
assert(q.tick(reply('mapped-hdr10', {cap=true})).hdr_path == 'mapped-hdr10')
assert(q.status().hdr_fallback == nil)
assert(q.tick(reply('mapped-sdr', {reason='display-hdr10-unavailable'})).hdr_path == 'mapped-sdr')
assert(q.tick(reply('mapped-sdr', {transfer='hlg'})).hdr_path == 'pending')
assert(q.add == 1 and q.remove == 0 and q.requests == 1, 'WSI polling must NOT rebuild filters or reset history')
q.set('hdr.mode', passthrough)
assert(q.signal() == 'passthrough' and q.status().hdr_path == 'pending' and q.remove == 1)
assert(q.tick(reply('passthrough')).hdr_path == 'passthrough')
q.set('hdr.mode', shader)
assert(q.signal() == 'sdr' and q.status().hdr_path == 'pending' and q.add == 2)
local unknown_sdr = reply('mapped-sdr', {sdr=true, bits=16, reason='swapchain-sdr-rejected'})
unknown_sdr['swapchain-transfer'], unknown_sdr['swapchain-primaries'] = nil, nil
assert(q.tick(unknown_sdr).hdr_path == 'unconfirmed')
assert(q.status().status:find('SDR rejected'))
assert(q.tick(reply('mapped-sdr', {sdr=true})).hdr_path == 'mapped-sdr')
assert(q.stop().hdr_path == 'native' and q.status().hdr_requested_path == 'native')
print(string.format('HDR210 Lua policy: %d configurations + 23 transition/guard assertions + 12 Windows menu checks passed', count))
