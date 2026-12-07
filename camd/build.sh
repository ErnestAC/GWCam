#!/bin/sh
# Build camd for the camera (ARMv5, uClibc 0.9.33).
# Links against the camera's own libc (from the flash backup) so only functions the
# camera actually has are used. No vendor libraries: camd drives the kernel drivers directly.
set -e
cd "$(dirname "$0")"
ROOT=..
TC=$ROOT/toolchain/armv5-eabi--uclibc--stable-2024.05-1/bin/arm-linux
CAMLIB=$ROOT/re/rootfs/lib

[ -f "$CAMLIB/libc.so.0" ] || { echo "unpack the backup first: unsquashfs -d $ROOT/re/rootfs $ROOT/backup-original/mtd4.bin"; exit 1; }

mkdir -p out linklibs
cp -f "$CAMLIB/libuClibc-0.9.33.2.so" linklibs/libc.so.0

$TC-gcc -std=gnu99 -Os -Wall -Wextra -Wno-unused-result -march=armv5te -mtune=arm926ej-s -msoft-float \
  -o out/camd camd.c \
  -nodefaultlibs \
  linklibs/libc.so.0 -lgcc \
  -Wl,--dynamic-linker=/lib/ld-uClibc.so.0 \
  -Wl,-rpath-link,linklibs
$TC-strip out/camd
ls -la out/camd
$TC-readelf -d out/camd | grep NEEDED
