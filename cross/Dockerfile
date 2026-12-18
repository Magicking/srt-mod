# Cross-build srt-mod for norns (Raspberry Pi OS bullseye, armhf) from any
# x86_64 Docker host, no emulation needed for the build itself.
# qemu-user-static is included only to smoke-test the ARM binaries.
FROM debian:11.11-slim
ARG ARCH=armhf
ARG TRIPLE=arm-linux-gnueabihf
# bullseye (glibc 2.31) to match Raspberry Pi OS bullseye on norns; it is
# end-of-life, so packages come from the Debian archive
RUN printf 'deb http://archive.debian.org/debian bullseye main\ndeb http://archive.debian.org/debian-security bullseye-security main\n' \
      > /etc/apt/sources.list && \
    dpkg --add-architecture ${ARCH} && apt-get -o Acquire::Check-Valid-Until=false update && \
    apt-get install -y --no-install-recommends \
      ca-certificates git cmake make pkg-config file \
      g++-${TRIPLE} gcc-${TRIPLE} libc6-dev-${ARCH}-cross \
      libjack-jackd2-dev:${ARCH} liblua5.3-dev:${ARCH} libcairo2-dev:${ARCH} \
      qemu-user-static lua5.3:${ARCH} && \
    rm -rf /var/lib/apt/lists/*
ENV PKG_CONFIG_LIBDIR=/usr/lib/${TRIPLE}/pkgconfig:/usr/share/pkgconfig \
    TRIPLE=${TRIPLE}
WORKDIR /src
