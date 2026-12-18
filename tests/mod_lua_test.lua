-- Runs mod/lib/mod.lua against stubbed norns globals and the real
-- srt_mod.so (via matron_shim). Usage, from tests/run_tests.sh:
--   LD_PRELOAD=matron_shim.so lua mod_lua_test.lua <norns-lua-dir> <code-dir> <data-dir> <port>
local norns_lua, code_dir, data_dir, port = arg[1], arg[2], arg[3], tonumber(arg[4])
package.path = norns_lua .. "/lib/?.lua;" .. package.path

local function check(cond, msg) if not cond then error("FAIL: " .. msg, 2) end end

-- norns globals the mod touches
util = require 'util'
paths = { code = code_dir .. "/" }
_path = { data = data_dir .. "/" }
local shim = require 'matron_shim'

local function new_metro()
  local t = { running = false }
  function t:start(time) self.running = true; self.time = time end
  function t:stop() self.running = false end
  return t
end
metro = { [34] = new_metro(), [36] = new_metro() }
metro[36].event = function() end            -- core screensaver
metro.init = function(f, time) local t = new_metro(); t.id = 99; t.event = f; return t end
metro.free = function() end

local flips, peeks, order = 0, 0, {}
_norns = {
  screen_update = function() flips = flips + 1; order[#order + 1] = "flip" end,
  screen_peek = function(x, y, w, h)
    peeks = peeks + 1; order[#order + 1] = "peek"
    return shim.peek()
  end,
  get_time = function()
    local t = shim.now()
    return math.floor(t), math.floor((t % 1) * 1e6)
  end,
  execute = function(cmd) local p = io.popen(cmd); local out = p:read("a"); p:close(); return out end,
}
local drawn = {}
screen = setmetatable({ ping = function() end }, {
  __index = function(_, k) return function(...) drawn[#drawn + 1] = k end end,
})

local hooks, menus = {}, {}
package.preload['core/mods'] = function()
  return {
    this_name = "srt-mod",
    hook = { register = function(which, _, f) hooks[which] = f end },
    menu = { register = function(name, m) menus[name] = m end,
             redraw = function() menus["srt-mod"].redraw() end,
             exit = function() end },
  }
end

-- preexisting settings file: custom port
os.execute("mkdir -p " .. data_dir .. "/srt-mod")
local f = io.open(data_dir .. "/srt-mod/settings.lua", "w")
f:write("return { port = " .. port .. ", audio = false }\n")
f:close()

dofile(code_dir .. "/srt-mod/lib/mod.lua")
check(hooks.system_post_startup and hooks.system_pre_shutdown, "hooks registered")
check(menus["srt-mod"], "menu registered")

hooks.system_post_startup()
check(srt_mod and srt_mod.config().port == port, "settings file applied")
check(not srt_mod.is_running(), "lazy start")

for _ = 1, 5 do _norns.screen_update() end
check(flips == 5, "original screen_update still called")
check(srt_mod.is_running(), "started on first flip")
check(srt_mod.url():find(tostring(port)), "listening on configured port")
check(not srt_mod.audio_active(), "audio disabled by settings")

check(metro[34].running, "ping metro running")
check(peeks == 0, "no screen reads while nobody watches")

-- a viewer joins: the next ping sends the current screen
local viewer = io.popen("timeout 2 srt-live-transmit -q 'srt://127.0.0.1:" .. port .. "' file://con >/dev/null 2>&1; echo done")
for _ = 1, 20 do shim.sleep(0.05); if srt_mod.clients() > 0 then break end end
check(srt_mod.clients() > 0, "viewer connected")
metro[34].event()
check(peeks == 1, "ping captured screen for new viewer")
order = {}
shim.sleep(0.05)
_norns.screen_update()
check(order[1] == "peek" and order[2] == "flip", "peek queued before the flip")
-- burst faster than the stream rate: extra flips skipped, trailing frame sent by ping
local p0 = peeks
for _ = 1, 5 do _norns.screen_update() end
check(peeks == p0, "burst rate-limited")
shim.sleep(0.02)
metro[34].event()
check(peeks == p0 + 1, "trailing frame sent by ping")
metro[34].event()
check(peeks == p0 + 1, "no capture when nothing changed")
-- screensaver: one more capture of whatever it left on screen
metro[36].event()
metro[34].event()
check(peeks == p0 + 2, "capture after screensaver")
viewer:read("a"); viewer:close()

-- menu: select "scale", bump it, apply
local m = menus["srt-mod"]
m.init()
m.redraw()
check(#drawn > 0, "menu draws")
m.enc(2, 1)
m.enc(3, 1)
m.key(3, 1)
check(srt_mod.config().scale == 2, "menu applied scale")
local saved = dofile(data_dir .. "/srt-mod/settings.lua")
check(saved.scale == 2 and saved.port == port, "menu saved settings")

-- push (caller) mode from the menu; the norns keyboard is stubbed
local te_cb, te_default
package.preload['textentry'] = function()
  return { enter = function(cb, default) te_cb, te_default = cb, default end }
end
-- record drawn text to see which rows the menu shows
local labels = {}
screen.text = function(t) labels[#labels + 1] = t end
local function has_label(name)
  m.enc(2, 50); labels = {}; m.redraw()
  for _, l in ipairs(labels) do if l == name then return true end end
  return false
end
check(not has_label("host"), "host hidden in listener mode")
m.enc(2, 50)                 -- last visible item: mode
m.enc(3, 1)                  -- -> caller
check(has_label("host") and has_label("stream id"), "host/stream id shown in caller mode")
m.enc(2, -50); m.enc(2, 6)   -- mode
m.key(3, 1)                  -- commit without host: saved, not applied
check(srt_mod.config().mode == "listener", "caller without host not applied")
check(dofile(data_dir .. "/srt-mod/settings.lua").mode == "caller", "caller mode saved")
m.enc(2, 1)                  -- host
m.key(3, 1)
check(te_cb and te_default == "", "host keyboard opened")
te_cb("  127.0.0.1 ")
check(srt_mod.config().mode == "caller" and srt_mod.config().host == "127.0.0.1", "host applied")
check(srt_mod.config().port == port, "remote port kept")
te_cb, te_default = nil, nil
m.enc(2, 1)                  -- stream id
m.key(3, 1)
te_cb("publish:norns")
check(srt_mod.config().streamid == "publish:norns", "stream id applied")
check(dofile(data_dir .. "/srt-mod/settings.lua").streamid == "publish:norns", "stream id saved")
m.key(3, 1)
te_cb(nil)                   -- cancelled: unchanged
check(srt_mod.config().streamid == "publish:norns", "cancel keeps stream id")
m.key(3, 1)
te_cb("")
check(srt_mod.config().streamid == "", "empty clears stream id")
check(dofile(data_dir .. "/srt-mod/settings.lua").streamid == nil, "cleared stream id not saved")
m.enc(2, -2); m.enc(3, -1)   -- mode -> listener
m.key(3, 1)
check(srt_mod.config().mode == "listener", "back to listener")
check(srt_mod.url():find(tostring(port)), "listening again")

for _ = 1, 3 do _norns.screen_update() end
m.deinit()

hooks.system_pre_shutdown()
check(not srt_mod.is_running(), "shutdown")
print("mod_lua_test: OK")
