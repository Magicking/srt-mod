## Scripting srt-mod

The mod hooks `_norns.screen_update`, so every `screen.update()` from a script or a menu also updates the stream. Streaming starts on the first screen update after boot. The global `srt_mod` table is available to scripts and the maiden console.

| method | description |
| --- | --- |
| `srt_mod.start()` / `srt_mod.stop()` | resume or pause updating all streams (viewers stay connected and see the last picture) |
| `srt_mod.is_running()` | `true` while streams are being updated |
| `srt_mod.create_image_sender(image, name [, port])` | stream an offscreen image (from `screen.create_image`) on its own port. Returns the port, which defaults to the next free one after the screen's, or `nil` on failure. See [examples/send_image.lua](../mod/examples/send_image.lua). |
| `srt_mod.destroy_image_sender(image)` | stop that image's stream. **Call it in your script's `cleanup()`** before the image is freed. |
| `srt_mod.clients([image])` | number of connected viewers of the screen (or of `image`) |
| `srt_mod.url([image])` | description of the stream endpoint |
| `srt_mod.configure{...}` | change settings (see the [User's Guide](User's%20Guide.md#settings)): `port`, `latency_ms`, `scale`, `fps_divisor`, `gop_seconds`, `audio_bits`, `max_clients`, `bind`, `mode` (`"listener"`/`"caller"`), `host`, `streamid` (caller mode). Applied at once: the screen stream restarts and viewers reconnect. Not saved: the mod menu saves. |
| `srt_mod.config()` | the current settings as a table |
| `srt_mod.init_audio([left, right])` / `srt_mod.init_audio{port1, ..., portN}` | stream JACK audio, by default from `crone:output_1/2`. The table form takes 1–8 ports. |
| `srt_mod.cleanup_audio()` / `srt_mod.audio_active()` | stop audio / check whether it is on |
| `srt_mod.version()` | mod version string |

### Example: streaming softcut only, in 4 channels

```lua
srt_mod.cleanup_audio()
srt_mod.init_audio{ "softcut:output_1", "softcut:output_2", "crone:output_1", "crone:output_2" }
```

### Example: a large offscreen canvas

```lua
function init()
  canvas = screen.create_image(256, 128)
  print("canvas at port", srt_mod.create_image_sender(canvas, "canvas"))
end

function redraw_canvas()
  screen.draw_to(canvas, function()
    screen.clear()
    -- ... draw at 256x128 ...
  end)
  -- the image stream picks up the change on the next screen.update()
end

function cleanup()
  srt_mod.destroy_image_sender(canvas)
end
```

Image streams are sent with each screen update, so drawing to a large image at 60 fps costs CPU. Update it only as often as you need to.
