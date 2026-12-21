# AGENTS.md

Guidance for coding agents (and humans) working on **srt-mod**, a [norns](https://monome.org/norns) mod that streams the screen and optional audio over SRT as MPEG-TS (H.264 lossless video + LPCM audio).

## Mental model

```
matron (Lua thread)                     srt_mod.so (C++)
  mod/lib/mod.lua  ── screen_peek ──►  srt_mod.update(levels)
    hooks, menu                            │  h264_enc (I_PCM / P_Skip)
                                           ▼
JACK callback ── spsc_ring ──► lpcm ──► ts_mux ──► stream_sender (worker thread)
                                                     └─ libsrt: listener fan-out or caller
```

* `src/` — C++11 Lua module (`srt_mod.so`). Built-in H.264 encoder, LPCM packer, TS muxer; libsrt is the only dependency.
* `mod/lib/mod.lua` — norns mod hooks and the SYSTEM > MODS page. `mod/examples/` — script examples.
* `tests/` — host tests; `tests/matron_shim.c` stands in for matron.
* `cross/` — Docker cross-build (Debian 11, glibc 2.31) for armhf and arm64.
* `docs/` — user, scripting and developer docs. `site/` — static landing page (GitHub Pages).

Full layout table and rationale: [docs/Developing.md](docs/Developing.md). Read it before non-trivial changes.

## Commands

| task | command |
| --- | --- |
| build on norns / Debian | `./build.sh` (→ `build/srt-mod.zip`; extra args go to cmake) |
| fast dev build | `./build.sh -DSRT_MOD_SYSTEM_SRT=ON` |
| cross-build armhf (default norns) | `cross/build.sh` (→ `build-armhf/srt-mod.zip`) |
| cross-build arm64 | `ARCH=arm64 cross/build.sh` |
| full host test suite | `tests/run_tests.sh` |

Tests need ffmpeg built with libsrt, python3, Lua + headers (`LUA`/`LUA_PKG` default `lua5.4`), cairo and jack headers, and the norns Lua tree at `../norns` (override with `NORNS_LUA`). If you cannot run them, say so; do not claim a change is verified.

## Invariants (do not break)

1. **Bit-exact video.** Frames are H.264 Constrained Baseline with `I_PCM` macroblocks, `P_Skip` for unchanged ones, deblocking off. Decoded output must equal the screen exactly; `tests/run_tests.sh` checks this against ffmpeg. No lossy shortcuts.
2. **One small dependency.** libsrt is fetched at the pinned `SRT_GIT_TAG` in `CMakeLists.txt`, built static, encryption **off** (no OpenSSL). Do not add libraries. Bumping libsrt means updating the tag and the license note in `README.md`.
3. **C++11, glibc 2.31.** Must build with the Debian 11 cross toolchain in `cross/Dockerfile` and load on Raspberry Pi OS bullseye. Keep the `.so` small (~500 KB).
4. **Screen capture via `_norns.screen_peek`.** matron draws on its own screen thread; never read the cairo surface from the Lua thread for the main screen (causes flicker / half-drawn frames). `mod.lua` peeks just before the flip and passes levels to `srt_mod.update(levels)`. Capture nothing while no viewer is connected.
5. **Runtime-resolved matron symbols.** `src/norns_compat.h` resolves `screen_context_get_primary` with `dlsym` under both the C name and the C++-mangled name, so one binary loads into classic matron and the converged C++ `norns` binary. Do not link against matron or include norns headers.
6. **Real-time audio path.** The JACK callback only writes into the lock-free `spsc_ring`; no allocation, locks, logging or syscalls there.
7. **Lua API stability.** `srt_mod.*` is public (see [docs/Scripting.md](docs/Scripting.md)). Additive changes only unless the docs and a release note say otherwise.

## Conventions

* Match the surrounding style; keep code compact and commented where behavior is non-obvious (threading, timestamps, bitstream syntax).
* Behavior or settings change → update the matching doc: [User's Guide](docs/User's%20Guide.md), [Scripting](docs/Scripting.md), [Developing](docs/Developing.md).
* Hardware-facing changes → run the on-device checklist at the end of `docs/Developing.md`, or state it was not run.
* Commits and PRs carry no AI attribution: no `Co-Authored-By: Claude …` trailers, no "Generated with Claude Code" lines.
* Never commit `build/` or `build-*/` outputs. Releases are built by CI (`.github/workflows/release.yml`) on `v*` tags: `srt-mod.zip` (armhf) and `srt-mod-arm64.zip`.
* License: MIT for this repo; libsrt is MPL-2.0 and statically linked — keep the attribution in `README.md`.
