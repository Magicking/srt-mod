#!/bin/sh
# Cross-build srt-mod.zip for norns in Docker:
#   cross/build.sh            -> build-armhf/srt-mod.zip (32-bit norns images)
#   ARCH=arm64 cross/build.sh -> build-arm64/srt-mod.zip
set -e
cd "$(dirname "$0")/.."
ARCH=${ARCH:-armhf}
case "$ARCH" in
  armhf) TRIPLE=arm-linux-gnueabihf ;;
  arm64) TRIPLE=aarch64-linux-gnu ;;
  *) echo "unknown ARCH $ARCH"; exit 1 ;;
esac
IMAGE=srt-mod-cross-$ARCH:11.11
docker build -q -t "$IMAGE" --build-arg ARCH=$ARCH --build-arg TRIPLE=$TRIPLE cross >/dev/null
docker run --rm -u "$(id -u):$(id -g)" -v "$PWD:/src" "$IMAGE" sh -c "
  cmake -S . -B build-$ARCH -DCMAKE_TOOLCHAIN_FILE=/src/cross/toolchain.cmake \
        -DSRT_MOD_BUILD_TESTS=\${TESTS:-OFF} $* &&
  cmake --build build-$ARCH -j\$(nproc) &&
  cmake --build build-$ARCH --target install-zip >/dev/null &&
  file build-$ARCH/srt_mod.so"
ls -l "build-$ARCH/srt-mod.zip"
