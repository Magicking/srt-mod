## srt-mod User's Guide

**Contents:**
* [The stream](#the-stream)
* [Settings](#settings)
* [Viewing the stream](#viewing-the-stream)
  * [OBS Studio](#obs-studio)
  * [VLC](#vlc)
  * [ffplay / ffmpeg](#ffplay--ffmpeg)
  * [TouchDesigner](#touchdesigner)
  * [Resolume, Max/Jitter and others](#resolume-maxjitter-and-others)
  * [Mobile devices](#mobile-devices)
* [Caller mode (pushing to a server)](#caller-mode-pushing-to-a-server)
* [Troubleshooting](#troubleshooting)

## The stream

By default norns listens for SRT connections on **UDP port 9000**. Up to 4 viewers can watch at once. Each viewer opens:

```
srt://<norns-ip>:9000
```

The norns IP is shown at the top of **SYSTEM > MODS > SRT-MOD** and in **SYSTEM > WIFI**.

The stream is MPEG-TS with:

* **video**: H.264 Constrained Baseline at 128×64 (or a multiple, see *scale*), full-range grayscale, variable frame rate up to 60 fps. The picture is lossless.
* **audio** (if enabled): 48 kHz stereo uncompressed LPCM (Blu-ray style), 16 or 24 bit, taken from `crone:output_1/2`, which is everything you hear from norns. 16-bit stereo uses about 1.5 Mbit/s.

## Settings

Change these in **SYSTEM > MODS > SRT-MOD** (E2 selects, E3 changes, K3 applies and saves), or by editing `~/dust/data/srt-mod/settings.lua` in maiden and restarting.

| setting | default | notes |
| --- | --- | --- |
| `port` | 9000 | UDP port. Image streams from scripts use the next free ports (9001, ...). |
| `scale` | 1 | Integer upscale (1–8) applied before encoding, for apps that blur small pictures. The bitrate grows with the square of the scale. Scaling in the viewer with nearest-neighbour filtering is usually better. |
| `fps_divisor` (frame rate) | 1 | Sends every Nth screen update: 60, 30, 20 or 15 fps. |
| `latency_ms` | 120 | SRT latency: how long lost packets may take to be resent. Raise it on bad Wi-Fi, lower it on a wired LAN. The viewer's latency setting counts too, and the larger of the two wins. |
| `gop_seconds` | 1 | Longest gap between full frames. A full frame is also sent as soon as a viewer connects. |
| `audio` | true | Stream crone's output as well. |
| `audio_bits` | 16 | 16 or 24. |
| `mode` / `host` / `streamid` | listener | **mode**: *listen* or *push*. In push mode the menu also shows **host** and **stream id**, and **port** becomes the remote port. See [caller mode](#caller-mode-pushing-to-a-server). |

## Viewing the stream

ffmpeg-based apps analyse a live stream for about 5 seconds before showing it. That is ffmpeg's default for any MPEG-TS input, not something specific to norns. Where an app lets you pass ffmpeg options, use:

```
-fflags nobuffer -analyzeduration 100000 -probesize 32768
```

### OBS Studio
*(PC/Mac/Linux, no plugin)*

1. Click **+** under **Sources** and add a **Media Source**.
2. Untick **Local File**. Set **Input** to `srt://<norns-ip>:9000` and leave **Input Format** empty.
3. Set **Network Buffering** to `0 MB`. Tick **Restart playback when source becomes active**, and untick **Use hardware decoding when available**.
4. Optional: if your OBS version has an **FFmpeg Options** field, enter `fflags=nobuffer analyzeduration=100000 probesize=32768` there to start faster.
5. Right-click the source, choose **Scale Filtering > Point**, and stretch it to keep the pixels crisp.

To overlay the screen on other video, add **Filters > Luma Key** (Luma Max `1.0`, Luma Min `0.002`, Smooth `0`).

To hear norns, open **Edit > Advanced Audio Properties** and set the source's **Audio Monitoring** as you need.

### VLC
*(PC/Mac/Linux/iOS/Android, version 3.0 or later)*

**Media > Open Network Stream**, then enter `srt://<norns-ip>:9000`. To reduce delay, open **Show more options** and set **Caching** to 150 ms.

### ffplay / ffmpeg

```sh
# watch with low latency
ffplay -fflags nobuffer -flags low_delay -analyzeduration 100000 -probesize 32768 \
       -vf scale=iw*4:ih*4:flags=neighbor "srt://norns.local:9000"

# record the screen and audio without re-encoding
ffmpeg -i "srt://norns.local:9000" -c copy norns.ts

# make a crisp 1080p video for sharing
ffmpeg -i norns.ts -vf "scale=1920:960:flags=neighbor,pad=1920:1080:0:60" -c:v libx264 -crf 18 -c:a aac norns.mp4
```

### TouchDesigner
*(PC/Mac)*

Recent TouchDesigner builds can open SRT in the **Video Stream In TOP**: set the **URL** to `srt://<norns-ip>:9000`. Older builds can't; use OBS as a bridge (next section). On the TOP, set **Common > Viewer smoothness** to *Nearest Pixel*.

### Resolume, Max/Jitter and others

These apps can't open SRT directly. Use OBS as the bridge: view the stream in OBS as above, then send it on with OBS's NDI/Syphon/Spout/virtual camera output. Alternatively, use any SRT gateway that outputs NDI. Most video mixers, hardware decoders and streaming servers (SRS, MediaMTX) accept SRT natively.

### Mobile devices

VLC for iOS and Android opens `srt://` URLs from **Network > Open Network Stream**.

## Caller mode (pushing to a server)

By default norns *listens* and viewers call it. To have norns *call* a remote SRT listener instead, for example a MediaMTX or SRS server, a cloud relay, or OBS on another network:

1. Open **SYSTEM > MODS > SRT-MOD**, select **mode**, turn E3 right to **push**, and press K3. The status reads `set host` until a host is entered.
2. Select **host** and press K3 to open the keyboard. Type the server's name or IP and confirm. The setting is saved and applied at once.
3. Optional: select **stream id**, press K3 and enter the id the server expects. Leave it empty for none.
4. Set **remote port** to the server's port and press K3.

K2 in the keyboard cancels without changing anything. Turning **mode** back to **listen** and pressing K3 returns to listener mode.

You can also edit `~/dust/data/srt-mod/settings.lua`:

```lua
return {
  mode = "caller",
  host = "relay.example.net",
  port = 8890,
  streamid = "publish:norns",   -- MediaMTX syntax; SRS uses "#!::r=live/norns,m=publish"
}
```

norns retries every second until the listener is up and reconnects by itself. Scripts' image streams always listen locally.

Viewers who join through a relay get their first picture at the next scheduled full frame, up to `gop_seconds` later (norns only knows about its own connection to the relay). Set `gop_seconds = 0.5` for faster joins; each full frame costs about 12 KB.

Relays and platforms that only accept AAC audio (RTMP, YouTube, Twitch) need a transcoding step, because srt-mod sends uncompressed LPCM:

```sh
ffmpeg -fflags nobuffer -i "srt://relay.example.net:8890?streamid=read:norns" \
  -vf "scale=1920:960:flags=neighbor,pad=1920:1080:0:60,format=yuv420p" \
  -c:v libx264 -preset veryfast -b:v 4500k -g 120 -c:a aac -b:a 160k \
  -f flv "rtmp://a.rtmp.youtube.com/live2/<stream-key>"
```

Quick test listener on a computer: `ffplay -fflags nobuffer "srt://0.0.0.0:8890?mode=listener"`.

## Troubleshooting

* **Connection refused or timing out**: check that the computer and norns are on the same network, and that UDP port 9000 isn't blocked by a firewall on the viewer's side or by "client isolation" on guest Wi-Fi. The mod page shows the client count.
* **Picture appears after a few seconds**: that is ffmpeg probing. Use the low-latency options above.
* **Glitches on bad Wi-Fi**: raise `latency` to 250–500 ms. A damaged picture repairs itself at the next full frame, within `gop_seconds`.
* **No audio**: audio needs JACK at 48 kHz, which is the norns default. Check maiden's log for `srt-mod audio:` lines.
* Logs: everything srt-mod prints starts with `srt-mod:` in the matron log.
