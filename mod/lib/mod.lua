--
-- srt-mod: stream the norns screen (and audio) over SRT
--

local mod = require 'core/mods'

local this_name = mod.this_name
local settings_dir = _path.data .. this_name .. "/"
local settings_path = settings_dir .. "settings.lua"

-- user settings, persisted in ~/dust/data/srt-mod/settings.lua
-- (push/caller mode: set mode, host and stream id in the menu or in the file)
local defaults = {
  port = 9000,
  latency_ms = 120,
  scale = 1,
  fps_divisor = 1,
  gop_seconds = 1,
  audio = true,
  audio_bits = 16,
  mode = "listener",
  host = nil,
  streamid = nil,
}

local settings = {}

-- settings.lua is a plain `return { key = value, ... }` table, easy to edit
-- in maiden; it is evaluated with an empty environment.
local function load_settings()
  for k, v in pairs(defaults) do settings[k] = v end
  if util.file_exists(settings_path) then
    local chunk, err = loadfile(settings_path, "t", {})
    local ok, saved = false, nil
    if chunk then ok, saved = pcall(chunk) end
    if ok and type(saved) == "table" then
      for k, v in pairs(saved) do
        if defaults[k] == nil or type(v) == type(defaults[k]) then settings[k] = v end
      end
    else
      print("srt-mod: could not read " .. settings_path .. ": " .. tostring(err or saved))
    end
  end
end

local function save_settings()
  util.make_dir(settings_dir)
  local keys = {}
  for k in pairs(settings) do keys[#keys + 1] = k end
  table.sort(keys)
  local f = io.open(settings_path, "w")
  if not f then
    print("srt-mod: cannot write " .. settings_path)
    return
  end
  f:write("-- srt-mod settings (mode = \"caller\" + host = \"...\" pushes to a listener; also set in SYSTEM > MODS)\n")
  f:write("return {\n")
  for _, k in ipairs(keys) do
    local v = settings[k]
    f:write(string.format("  %s = %s,\n", k, type(v) == "string" and string.format("%q", v) or tostring(v)))
  end
  f:write("}\n")
  f:close()
end

local function apply_settings()
  local ok, err = pcall(srt_mod.configure, {
    port = settings.port,
    latency_ms = settings.latency_ms,
    scale = settings.scale,
    fps_divisor = settings.fps_divisor,
    gop_seconds = settings.gop_seconds,
    audio_bits = settings.audio_bits,
    mode = settings.mode,
    -- "" rather than nil: configure keeps the old value for a nil field
    host = settings.host or "",
    streamid = settings.streamid or "",
  })
  if not ok then print("srt-mod: " .. tostring(err)) end
end

local function set_audio(on)
  if on and not srt_mod.audio_active() then
    srt_mod.init_audio()
  elseif not on and srt_mod.audio_active() then
    srt_mod.cleanup_audio()
  end
end

mod.hook.register("system_post_startup", "srt-system-post-startup", function()
  package.cpath = package.cpath .. ";" .. paths.code .. this_name .. "/lib/?.so"
  srt_mod = require 'srt_mod'

  load_settings()
  apply_settings()

  local started = false

  -- Hook the single low-level screen-flip primitive (_norns.screen_update)
  -- rather than screen.update(): scripts, system menu pages and the
  -- low-battery screen all bottom out in it, so the stream stays live
  -- whatever is on screen.
  local function ensure_started()
    if not started then
      -- start on the first screen update rather than at boot, so viewers
      -- don't see a half-initialised system
      started = true
      srt_mod.init()
      if settings.audio then srt_mod.init_audio() end
      srt_mod.start()
    end
  end

  -- norns draws on a separate screen thread: _norns.screen_update() and
  -- every screen.* call only queue work. Reading the surface straight away
  -- would catch the next frame half drawn (flicker, blank menu pages), so
  -- frames are read with _norns.screen_peek, which runs on the screen thread
  -- after everything queued before it.
  local peek = _norns.screen_peek
  local fps_choices = { 60, 30, 20, 15 }
  local last_capture = 0
  local pending = false

  local function capture()
    pending = false
    last_capture = util.time()
    if srt_mod.clients() == 0 then
      srt_mod.update(false)      -- nobody watching the screen: images only
    elseif peek then
      srt_mod.update(peek(0, 0, 128, 64))
    else
      srt_mod.update()
    end
  end

  local function capture_if_due()
    local fps = fps_choices[settings.fps_divisor] or 60
    if util.time() - last_capture < 1 / fps - 0.002 then
      pending = true
    else
      capture()
    end
  end

  local original_screen_update = _norns.screen_update
  _norns.screen_update = function()
    ensure_started()
    -- queued before the flip: waits for this frame's drawing, not the flip
    capture_if_due()
    original_screen_update()
  end

  -- metro 34 (33 is left free for other mods): sends the last frame of a
  -- burst that the rate limit skipped, the screen as it is when a viewer
  -- joins, and keeps the stream fed while the screensaver stops screen
  -- updates.
  local srt_ping = metro[34]
  local watched = false
  srt_ping.event = function()
    if not started then return end
    local now_watched = srt_mod.clients() > 0
    if pending or (now_watched and not watched) then capture() end
    watched = now_watched
  end
  srt_ping:start(1 / 15)

  local original_ss_event = metro[36].event
  metro[36].event = function()
    original_ss_event()
    pending = true
  end
end)

mod.hook.register("system_pre_shutdown", "srt-system-pre-shutdown", function()
  if srt_mod then
    srt_mod.cleanup_audio()
    srt_mod.cleanup()
  end
end)

--
-- SYSTEM > MODS > SRT-MOD page
--

local m = {}
local selected = 1
local dirty = false
local ip = "?"
local status_timer = nil

local fps_choices = { 60, 30, 20, 15 }

local function caller() return settings.mode == "caller" end

-- fit a long host / stream id next to its label: keep the end, which is
-- usually the distinctive part (domain, stream name)
local function short(v)
  if v == nil or v == "" then return "-" end
  if #v > 14 then return ".." .. v:sub(-12) end
  return v
end

local items = {
  { name = "port", label = function() return caller() and "remote port" or "port" end,
    get = function() return tostring(settings.port) end,
    delta = function(d) settings.port = util.clamp(settings.port + d, 1024, 65535) end },
  { name = "scale",
    get = function() return settings.scale .. "x" end,
    delta = function(d) settings.scale = util.clamp(settings.scale + d, 1, 8) end },
  { name = "frame rate",
    get = function() return fps_choices[settings.fps_divisor] .. " fps" end,
    delta = function(d) settings.fps_divisor = util.clamp(settings.fps_divisor + d, 1, #fps_choices) end },
  { name = "latency",
    get = function() return settings.latency_ms .. " ms" end,
    delta = function(d) settings.latency_ms = util.clamp(settings.latency_ms + d * 20, 20, 2000) end },
  { name = "audio",
    get = function() return settings.audio and "on" or "off" end,
    delta = function(d) settings.audio = d > 0 end },
  { name = "audio bits",
    get = function() return tostring(settings.audio_bits) end,
    delta = function(d) settings.audio_bits = d > 0 and 24 or 16 end },
  { name = "mode",
    get = function() return caller() and "push" or "listen" end,
    delta = function(d) settings.mode = d > 0 and "caller" or "listener" end },
  -- text items: K3 opens the norns keyboard, confirming applies at once
  { name = "host", show = caller, edit = { key = "host", heading = "push to host:" },
    get = function() return short(settings.host) end },
  { name = "stream id", show = caller, edit = { key = "streamid", heading = "stream id (empty = none):" },
    get = function() return short(settings.streamid) end },
}

local function visible()
  local list = {}
  for _, it in ipairs(items) do
    if not it.show or it.show() then list[#list + 1] = it end
  end
  return list
end

local function needs_host()
  return caller() and (settings.host == nil or settings.host == "")
end

local function status_line()
  if not srt_mod then return "not loaded" end
  if needs_host() then return "set host" end
  if caller() then
    return srt_mod.clients() > 0 and "connected" or "connecting"
  end
  return "clients: " .. srt_mod.clients()
end

-- save, then apply; caller mode without a host is saved but not applied
-- (configure would reject it), the status line asks for a host instead
local function commit()
  save_settings()
  if srt_mod and not needs_host() then
    apply_settings()
    set_audio(settings.audio)
  end
  dirty = false
end

local function edit_text(it)
  local key = it.edit.key
  require('textentry').enter(function(txt)
    if txt ~= nil then
      txt = txt:match("^%s*(.-)%s*$")
      settings[key] = txt ~= "" and txt or nil
      commit()
    end
    mod.menu.redraw()
  end, settings[key] or "", it.edit.heading)
end

m.key = function(n, z)
  if z == 0 then return end
  local it = visible()[selected]
  if n == 2 then
    mod.menu.exit()
  elseif n == 3 and it and it.edit then
    edit_text(it)
  elseif n == 3 and dirty then
    commit()
    mod.menu.redraw()
  end
end

m.enc = function(n, d)
  if n == 2 then
    selected = util.clamp(selected + d, 1, #visible())
  elseif n == 3 then
    local it = visible()[selected]
    if it and it.delta then
      it.delta(d)
      dirty = true
      selected = util.clamp(selected, 1, #visible())
    end
  end
  mod.menu.redraw()
end

m.redraw = function()
  local list = visible()
  screen.clear()
  screen.level(15)
  screen.move(0, 8)
  screen.text("SRT")
  screen.level(4)
  screen.move(128, 8)
  screen.text_right(status_line())
  screen.move(0, 17)
  if caller() then
    screen.text("push to " .. short(settings.host))
  else
    screen.text("srt://" .. ip .. ":" .. settings.port)
  end

  local first = util.clamp(selected - 2, 1, math.max(1, #list - 3))
  for i = first, math.min(first + 3, #list) do
    local y = 28 + (i - first) * 9
    screen.level(i == selected and 15 or 4)
    screen.move(0, y)
    screen.text(list[i].label and list[i].label() or list[i].name)
    screen.move(128, y)
    screen.text_right(list[i].get())
  end
  local hint = (list[selected] and list[selected].edit) and "K3: edit" or (dirty and "K3: apply")
  if hint then
    screen.level(15)
    screen.move(128, 63)
    screen.text_right(hint)
  end
  screen.update()
end

m.init = function()
  if next(settings) == nil then load_settings() end
  local out = util.os_capture("hostname -I") or ""
  ip = out:match("^(%S+)") or "no network"
  status_timer = metro.init(function() mod.menu.redraw() end, 1)
  if status_timer then status_timer:start() end
end

m.deinit = function()
  if status_timer then
    status_timer:stop()
    metro.free(status_timer.id)
    status_timer = nil
  end
end

mod.menu.register(this_name, m)
