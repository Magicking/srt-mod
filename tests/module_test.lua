-- Host test of the srt_mod Lua API, run by tests/run_tests.sh:
--   LD_PRELOAD=matron_shim.so lua module_test.lua <port> <seconds>
-- Draws a static 16-level test card on the "screen" plus an animated
-- offscreen image, streams both, and dumps the expected pictures.
local port = tonumber(arg[1] or 9200)
local seconds = tonumber(arg[2] or 6)

local shim = require 'matron_shim'
local srt = require 'srt_mod'

local function check(cond, msg) if not cond then error("FAIL: " .. msg, 2) end end

check(srt.version() == srt.VERSION, "version")
check(not pcall(srt.configure, { scale = 99 }), "configure rejects bad scale")
check(not pcall(srt.configure, { mode = "caller" }), "configure: caller needs host")
srt.configure { port = port, scale = 2, latency_ms = 80, gop_seconds = 0.5 }
local cfg = srt.config()
check(cfg.port == port and cfg.scale == 2 and cfg.mode == "listener", "config readback")

srt.init()
srt.start()
check(srt.is_running(), "running")
check(srt.url():find(tostring(port)), "url")

-- test card: 16 vertical bars of each level, with a box
for i = 0, 15 do shim.rect(i * 8, 0, 8, 64, i) end
shim.rect(40, 20, 48, 24, 15)
shim.dump("expect_screen.raw")

local img = shim.create_image(64, 32)
local img_port = srt.create_image_sender(img, "image")
check(img_port == port + 1, "image sender port " .. tostring(img_port))
check(srt.create_image_sender(img, "again") == nil, "duplicate image sender refused")

check(not pcall(srt.update, 1, 2), "update rejects two arguments")
srt.update(shim.peek():sub(1, 100))   -- wrong size: screen ignored, no crash

local t0 = os.time()
local frame = 0
local seen = 0
while os.time() - t0 < seconds do
  -- animate the image only
  shim.rect(0, 0, 64, 32, 0, img)
  shim.rect(frame % 64, 8, 8, 16, 15, img)
  -- the screen goes through the screen_peek path mod.lua uses on norns
  if frame % 2 == 0 then srt.update(shim.peek()) else srt.update(false) end
  seen = math.max(seen, srt.clients())
  frame = frame + 1
  shim.sleep(1 / 60)
end
print(string.format("frames=%d max_clients=%d img_clients=%d", frame, seen, srt.clients(img)))

-- reconfigure live: screen sender is recreated on the new port
srt.configure { port = port + 10 }
check(srt.url():find(tostring(port + 10)), "reconfigured url")
for _ = 1, 10 do srt.update(); shim.sleep(1 / 60) end

srt.destroy_image_sender(img)
check(srt.clients(img) == 0, "image sender gone")
srt.stop()
check(not srt.is_running(), "stopped")
srt.cleanup()
print("module_test: OK")
