#!/bin/sh
# Build srt-mod and copy it into ~/dust/code (run on norns, or in the
# norns-ci container). Pass extra cmake arguments through, e.g.
#   ./build.sh -DSRT_MOD_SYSTEM_SRT=ON
set -e
mkdir -pv build && cd build
cmake .. "$@"
make -j"$(nproc)" install-zip
[ -d /home/we/dust/code ] && make install-dust || true
