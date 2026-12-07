#!/bin/sh
# Build the camlab video server (modified ak_rtsp_demo) for the camera.
# Links against the vendor media libraries (SD card + camera /usr/lib from the flash backup)
# and the camera's own uClibc 0.9.33, so only functions the camera has are used.
set -e
cd "$(dirname "$0")"
ROOT=..
TC=$ROOT/toolchain/armv5-eabi--uclibc--stable-2024.05-1/bin/arm-linux
INC=$ROOT/anyka-fw/src/rtsp/include
SDLIB=$ROOT/anyka-fw/Factory/custom/lib
USRLIB=$ROOT/re/usrfs/lib
CAMLIB=$ROOT/re/rootfs/lib

mkdir -p out linklibs
cp -f "$CAMLIB/libuClibc-0.9.33.2.so" linklibs/libc.so.0
cp -f "$CAMLIB/libpthread-0.9.33.2.so" linklibs/libpthread.so.0
cp -f "$CAMLIB/libdl-0.9.33.2.so" linklibs/libdl.so.0
cp -f "$CAMLIB/libm-0.9.33.2.so" linklibs/libm.so.0
cp -f "$CAMLIB/librt-0.9.33.2.so" linklibs/librt.so.0

LIBS="plat_vi plat_thread plat_common plat_vpss plat_ipcsrv mpi_venc app_rtsp app_net plat_ai akae plat_drv mpi_aenc mpi_aed akstreamenc akuio"
# Link by name (-l) so the binary records bare library names: the vendor .so files have no SONAME.
OBJS="-L$SDLIB -L$USRLIB"
for l in $LIBS akispsdk akmedia akaudiocodec; do OBJS="$OBJS -l$l"; done

$TC-gcc -std=gnu99 -Os -march=armv5te -mtune=arm926ej-s -msoft-float -w \
  -I"$INC/libplat/include" -I"$INC/libmpi/include" \
  -o out/rtsp rtsp.c \
  -nodefaultlibs $OBJS \
  linklibs/libpthread.so.0 linklibs/libdl.so.0 linklibs/libm.so.0 linklibs/librt.so.0 linklibs/libc.so.0 -lgcc \
  -Wl,--dynamic-linker=/lib/ld-uClibc.so.0 \
  -Wl,--allow-shlib-undefined \
  -Wl,-rpath-link,linklibs:$SDLIB:$USRLIB
$TC-strip out/rtsp
ls -la out/rtsp
$TC-readelf -d out/rtsp | grep NEEDED | sed 's/.*\[/  needs [/'
