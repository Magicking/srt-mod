#!/bin/bash
# Host test suite. Needs: cmake, g++, ffmpeg (with libsrt), python3, a Lua
# interpreter + headers (default lua5.4 on desktop distros; the API used is
# identical to 5.3), cairo and jack headers.
#   tests/run_tests.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
SRC=$PWD
BUILD=${1:-build/host}
LUA=${LUA:-lua5.4}
LUA_PKG=${LUA_PKG:-lua5.4}
PORT=${PORT:-9300}
# low-latency receiver flags: without them ffmpeg analyzes 5 s of any live TS
LL="-fflags nobuffer -analyzeduration 100000 -probesize 32768"

cmake -S . -B "$BUILD" -DSRT_MOD_BUILD_TESTS=ON -DSRT_MOD_LUA_PKG="$LUA_PKG" >/dev/null
cmake --build "$BUILD" -j"$(nproc)" >/dev/null
BUILD=$(cd "$BUILD" && pwd)
WORK=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null || true; rm -rf "$WORK"' EXIT
cd "$WORK"
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; exit 1; }

# ---------------------------------------------------------------- codec/mux
for args in "1 16" "2 16" "3 24"; do
  set -- $args
  "$BUILD/encode_file" o.ts r.raw p.pcm "$1" "$2" 2>/dev/null
  fmt=s16le; [ "$2" = 24 ] && fmt=s32le
  ffmpeg -v error -i o.ts -map 0:v -f rawvideo -pix_fmt gray d.raw -map 0:a -f $fmt d.pcm -y
  [ -s d.raw ] && cmp -s r.raw d.raw || fail "video not bit-exact (scale $1)"
  [ -s d.pcm ] && cmp -s p.pcm d.pcm || fail "audio not bit-exact ($2-bit)"
  pass "file: H.264 scale $1 + LPCM $2-bit decode bit-exact"
done

# ------------------------------------------------------- live: Lua module
# module_test.lua draws a static test card and streams it at scale 2.
LD_PRELOAD="$BUILD/matron_shim.so" "$LUA" -e "package.cpath='$BUILD/?.so;'..package.cpath" \
  "$SRC/tests/module_test.lua" "$PORT" 7 > module.log 2>&1 &
MOD=$!
sleep 1
# two simultaneous viewers of the screen, one of the image
timeout -s INT 3 ffmpeg -v error $LL -i "srt://127.0.0.1:$PORT?mode=caller" \
  -map 0:v -frames:v 5 -f rawvideo -pix_fmt gray screen.raw -y &
timeout -s INT 3 ffmpeg -v error $LL -i "srt://127.0.0.1:$PORT?mode=caller" -map 0:v -t 1 -f null - &
timeout -s INT 3 ffmpeg -v error $LL -i "srt://127.0.0.1:$((PORT + 1))?mode=caller" \
  -map 0:v -frames:v 5 -f rawvideo -pix_fmt gray image.raw -y &
wait %2 %3 %4 2>/dev/null || true
# a late viewer must get a picture straight away (IDR on connect)
timeout -s INT 3 ffmpeg -v error $LL -i "srt://127.0.0.1:$PORT?mode=caller" \
  -map 0:v -frames:v 1 -f rawvideo -pix_fmt gray late.raw -y || true
wait $MOD || { cat module.log; fail "module_test.lua"; }
grep -q "module_test: OK" module.log || { cat module.log; fail "module_test.lua"; }
pass "Lua API (configure/init/start/update/image senders/reconfigure/cleanup)"

python3 - <<'PY' || fail "live screen stream not pixel-exact"
exp = open("expect_screen.raw", "rb").read()
up = bytearray()
for y in range(128):
    row = exp[(y // 2) * 128:(y // 2) * 128 + 128]
    up += bytes(b for b in row for _ in range(2))
for name in ("screen.raw", "late.raw"):
    got = open(name, "rb").read()
    assert len(got) >= len(up) and len(got) % len(up) == 0, (name, len(got))
    for i in range(0, len(got), len(up)):
        assert got[i:i + len(up)] == bytes(up), name
PY
pass "live: screen at scale 2 decodes pixel-exact (2 viewers + late joiner)"
[ "$(stat -c %s image.raw)" = $((128 * 64 * 5)) ] || fail "image stream size"
pass "live: image sender streams 64x32 @2x on its own port"

# ---------------------------------------------------- mod.lua integration
NORNS_LUA=${NORNS_LUA:-$SRC/../norns/lua}
if [ -f "$NORNS_LUA/lib/tabutil.lua" ]; then
  mkdir -p code/srt-mod data
  cp -r "$BUILD/srt-mod/." code/srt-mod/
  LD_PRELOAD="$BUILD/matron_shim.so" "$LUA" -e "package.cpath='$BUILD/?.so;'..package.cpath" \
    "$SRC/tests/mod_lua_test.lua" "$NORNS_LUA" "$PWD/code" "$PWD/data" $((PORT + 30)) > modlua.log 2>&1 \
    || { cat modlua.log; fail "mod.lua"; }
  pass "mod.lua: hooks, lazy start, peek-before-flip capture, rate limit + trailing frame, viewer join, settings, menu, push setup"
else
  echo "SKIP: mod.lua test (set NORNS_LUA to a norns lua/ directory)"
fi

# ------------------------------------------------- live: sender + audio
"$BUILD/stream_fake" $((PORT + 20)) 12 > fake.log 2>&1 &
FAKE=$!
sleep 0.5
timeout -s INT 3 ffmpeg -v error $LL -i "srt://127.0.0.1:$((PORT + 20))?mode=caller" \
  -map 0:a -t 1 -f s16le a.pcm -y || true
python3 - <<'PY' || fail "live audio"
import array, math
a = array.array("h", open("a.pcm", "rb").read())
l = a[0::2]
assert len(l) >= 40000, len(l)
# 1 kHz tone at 0.3 full scale on the left channel: RMS ~ 0.3/sqrt(2)
rms = math.sqrt(sum(x * x for x in l[:48000]) / min(len(l), 48000)) / 32767
assert 0.19 < rms < 0.23, rms
zc = sum(1 for i in range(1, 48000 if len(l) >= 48000 else len(l)) if (l[i - 1] < 0) != (l[i] < 0))
assert 1800 < zc * 48000 / min(len(l), 48000) < 2200, zc
PY
pass "live: LPCM audio arrives as a clean 1 kHz tone"
# reconnect after a viewer leaves
timeout -s INT 1 ffmpeg -v error $LL -i "srt://127.0.0.1:$((PORT + 20))?mode=caller" -f null - || true
timeout -s INT 3 ffmpeg -v error $LL -i "srt://127.0.0.1:$((PORT + 20))?mode=caller" \
  -map 0:v -frames:v 3 -f rawvideo -pix_fmt gray re.raw -y || true
[ "$(stat -c %s re.raw 2>/dev/null || echo 0)" = $((128 * 64 * 3)) ] || fail "reconnect"
wait $FAKE
[ "$(grep -c 'client connected' fake.log)" -ge 3 ] || { cat fake.log; fail "reconnect count"; }
pass "live: viewers can leave and reconnect"

echo "all tests passed"
