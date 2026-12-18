## Developing srt-mod

### Layout

| path | what |
| --- | --- |
| `src/h264_enc.*` | tiny H.264 Constrained Baseline encoder: `I_PCM` intra macroblocks, `P_Skip` for unchanged ones, deblocking off. Lossless and bit-exact. |
| `src/lpcm.*` | Blu-ray LPCM audio frame packer (TS `stream_type 0x80`, `HDMV` registration) |
| `src/ts_mux.*` | MPEG-TS muxer: PAT/PMT, PES, PCR, CRC32 |
| `src/stream_sender.*` | one SRT output: worker thread, listener fan-out or caller, timestamps, IDR on connect |
| `src/spsc_ring.h` | lock-free ring between the JACK callback and the sender thread |
| `src/srt_mod.cpp`, `src/srt_mod_audio.cpp` | Lua module and JACK client |
| `src/norns_compat.h` | the private matron bits used, resolved at runtime (see below) |
| `mod/lib/mod.lua` | mod hooks and the SYSTEM > MODS page |
| `tests/` | host tests (see below) |
| `cross/` | Docker cross-build for armhf and arm64 |

Dependencies: libsrt (fetched at a pinned tag, built static, encryption off) and pthreads. At runtime the module uses the host process's Lua, cairo and libjack. No norns source tree is needed to build.

### matron compatibility

Screen capture goes through `_norns.screen_peek(0, 0, 128, 64)`, not a direct read of the cairo surface. matron draws on its own screen thread: `_norns.screen_update()` and every `screen.*` call only queue work. A direct read from the Lua thread catches the next frame half drawn, which shows up as flicker and blank system-menu pages. `screen_peek` runs on the screen thread after everything queued before it, so `mod.lua` calls it just before the flip and passes the levels to `srt_mod.update(levels)`. Captures are limited to the stream frame rate; metro 34 sends the trailing frame of a burst and the current screen when a viewer joins. Nothing is read while nobody is watching. (`srt_mod.update()` with no argument still reads surfaces directly; image senders always work that way.)

`screen_context_get_primary()` is looked up with `dlsym` under both its C name and its C++-mangled name (`_Z26screen_context_get_primaryv`). The same binary therefore loads into the classic C matron and into the converged C++ `norns` binary, which is linked with `-export-dynamic`. The `_image_t` layout of `screen.create_image()` userdata is declared locally.

### Building

On a norns (or any Debian with `cmake g++ git pkg-config libjack-jackd2-dev liblua5.3-dev libcairo2-dev`):

```sh
./build.sh          # builds build/srt-mod.zip and copies the mod to ~/dust/code/srt-mod if present
```

Cross-compiling on an x86_64 machine with Docker (no emulation needed; Debian 11 toolchain, glibc 2.31 like Raspberry Pi OS bullseye):

```sh
cross/build.sh               # -> build-armhf/srt-mod.zip   (32-bit norns images)
ARCH=arm64 cross/build.sh    # -> build-arm64/srt-mod.zip
```

Useful CMake options: `-DSRT_MOD_SYSTEM_SRT=ON` (link the system libsrt; quicker for development), `-DSRT_MOD_BUILD_TESTS=ON`, `-DSRT_MOD_LUA_PKG=lua5.4` (desktop distros without Lua 5.3).

### Tests

```sh
tests/run_tests.sh
```

This builds with tests on and checks:

* H.264 + LPCM files decode **bit-exact** in ffmpeg (scales 1/2/3, 16- and 24-bit audio);
* the Lua API, driven by `tests/module_test.lua`, with `tests/matron_shim.c` standing in for matron;
* live SRT: two viewers plus a late joiner of the screen get the exact picture, and an image stream runs on its own port;
* `mod/lib/mod.lua` against stubbed norns globals and the real norns `lua/lib` (set `NORNS_LUA` if `../norns` is elsewhere): hooks, lazy start, screensaver metro, settings file, menu;
* live audio (1 kHz tone check), and viewers leaving and reconnecting.

Needs ffmpeg built with libsrt, python3, and a Lua interpreter with headers.

To run the ARM build itself under qemu-user inside the cross container (no binfmt or host changes):

```sh
TESTS=ON cross/build.sh -DSRT_MOD_BUILD_TESTS=ON
docker run --rm --network host -v "$PWD/..:/w" srt-mod-cross-armhf:11.11 sh -c '
  cd /w/srt-mod/build-armhf && qemu-arm-static -L /usr/arm-linux-gnueabihf \
    -E LD_PRELOAD=$PWD/matron_shim.so /usr/bin/lua5.3 \
    -e "package.cpath=\"./?.so;\"..package.cpath" ../tests/module_test.lua 9610 3'
```

### On-device checklist

1. Install the zip, enable the mod, restart. The matron log should show `srt-mod: initialized`.
2. `ffplay -fflags nobuffer "srt://<norns-ip>:9000"` shows the screen; menus and the screensaver keep updating.
3. Audio from crone outputs is audible and in sync.
4. `top`: CPU cost at 60 fps should stay around 1–2 %.
5. `mod/examples/send_image.lua`: K2 toggles a second stream on port 9001.
