# srt-mod for norns

[![build](https://github.com/Magicking/srt-mod/actions/workflows/build.yml/badge.svg)](https://github.com/Magicking/srt-mod/actions/workflows/build.yml) [![release](https://img.shields.io/github/v/release/Magicking/srt-mod)](https://github.com/Magicking/srt-mod/releases/latest) [![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE.md)

**[Project page with demo videos](https://magicking.github.io/srt-mod/)**

A [norns](https://monome.org/norns) mod that streams the screen, and optionally the audio, over [SRT](https://github.com/Haivision/srt) (Secure Reliable Transport) as a standard MPEG-TS stream. It plays in OBS Studio, VLC, ffmpeg/ffplay, TouchDesigner, GStreamer and anything else that can open an `srt://` URL, with no plugins.

It uses an open protocol and a single small dependency, and offers a Lua API for streaming extra offscreen images.

## Why SRT?

* **Open and dependency-light.** The only library the mod adds is libsrt, built from source, linked statically and built without encryption, so it needs no OpenSSL. The H.264 encoder, the LPCM packer and the MPEG-TS muxer are small built-in C++ (≈900 lines). The installed mod is one ~500 KB `.so` (a ~330 KB zip).
* **Pixel-exact.** Each frame is H.264 made of lossless `I_PCM` macroblocks. Unchanged macroblocks are skipped, so a mostly static norns screen costs a few kbit/s. The decoded picture matches the screen bit for bit.
* **Reliable over Wi-Fi.** SRT retransmits lost packets within a fixed latency budget (120 ms by default).
* **Works through routers.** Viewers connect to norns by IP. In *caller* mode norns can instead push to a remote SRT listener, such as a relay, a streaming server or OBS on another network.

Trade-offs: there is no automatic discovery (you type `srt://norns-ip:9000`), and ffmpeg-based viewers buffer for a few seconds unless you give them low-latency options (see the [User's Guide](docs/User's%20Guide.md)).

## How to use

### Installing and activating

1. From the maiden console:
   ```
   ;install https://github.com/Magicking/srt-mod/releases/latest/download/srt-mod.zip
   ```
   That is the 32-bit (armhf) build used by standard norns images. On a 64-bit image, install `srt-mod-arm64.zip` from the same [releases page](https://github.com/Magicking/srt-mod/releases/latest) instead.
2. In the norns menu, go to **SYSTEM > MODS**, scroll to **SRT-MOD**, and turn enc 3 clockwise to add a `+`. Then run **SYSTEM > RESTART**.
3. Open **SYSTEM > MODS > SRT-MOD** to see the stream URL (`srt://<norns-ip>:9000`) and the number of connected viewers, and to change the port, scale, frame rate, latency and audio. Press K3 to apply and save.
4. In OBS, add a **Media Source**, untick *Local File*, and enter `srt://<norns-ip>:9000`. See the [User's Guide](docs/User's%20Guide.md) for other apps.

## Documentation

* [User's Guide](docs/User's%20Guide.md): viewing the stream in OBS, VLC, ffplay, TouchDesigner and others; settings; caller mode.
* [Scripting](docs/Scripting.md): the `srt_mod` Lua API, including extra streams from offscreen images.
* [Developing](docs/Developing.md): building, cross-compiling, tests and how the stream is put together.
* [AGENTS.md](AGENTS.md): invariants and commands for contributors and coding agents.

Bugs and ideas: [open an issue](https://github.com/Magicking/srt-mod/issues). Pull requests welcome; see the checklist in the PR template.

## License and copyright

srt-mod is MIT licensed (see [LICENSE.md](LICENSE.md)).

The binary statically includes [libsrt](https://github.com/Haivision/srt) v1.5.7, © Haivision Systems Inc., licensed under the [Mozilla Public License 2.0](https://www.mozilla.org/MPL/2.0/). Its unmodified source is available at the link above, and `CMakeLists.txt` records the exact tag used.
