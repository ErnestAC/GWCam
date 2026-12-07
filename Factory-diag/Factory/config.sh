#!/bin/sh
# Diagnostic v3: v2 + full flash backup to SD + network tests from the camera's side + sensor config search.
/usr/sbin/net_manage.sh &

D=$(cd "$(dirname "$0")" 2>/dev/null && pwd)
[ -d "$D/custom" ] || D=/mnt/Factory
L="$D/diag3.log"
( echo "probe" > "$L" ) 2>/dev/null || L=/tmp/diag3.log
mkdir -p /tmp/www
log() { echo "$*" >> "$L"; cp "$L" /tmp/www/diag.txt 2>/dev/null; }
run() { echo "\$ $*" >> "$L"; ( "$@" ) >> "$L" 2>&1; echo "rc=$?" >> "$L"; cp "$L" /tmp/www/diag.txt 2>/dev/null; sync; }
BB="$D/custom/busybox"
LAPTOP=10.0.0.142

log "===== diag v3 $(date) D=$D ====="

# --- Services (same as v2)
run chmod +x "$BB" "$D/custom/ptz_daemon" "$D/custom/rtsp"
run "$BB" telnetd -p 2323 -l /bin/sh
run "$BB" httpd -p 8081 -h /tmp/www
export LD_LIBRARY_PATH=$D/custom/lib
"$D/custom/ptz_daemon" >> "$D/ptz.log" 2>&1 &
run "$BB" httpd -p 8080 -h "$D/custom/web_interface/www"

# --- Full backup of the camera's flash and config (read-only on the camera side)
B="$D/../backup"
mkdir -p "$B"
for n in 0 1 2 3 4 5 6 7; do
  run dd if=/dev/mtdblock$n of="$B/mtd$n.bin" bs=4096
done
run cp /proc/mtd "$B/proc_mtd.txt"
run tar cf "$B/etc_jffs2.tar" /etc/jffs2
run tar cf "$B/data.tar" /data
run sh -c "cd $B && $BB md5sum *.bin *.tar > md5sums.txt"
run ls -la "$B"

# --- Sensor/ISP config the RTSP server needs
run sh -c "tar tzf /etc/jffs2/sensor.tgz"
run sh -c "find / -xdev \( -name 'isp*.conf' -o -name '*gc1084*' \) 2>/dev/null"
run sh -c "ls -la /usr/local /usr/share 2>/dev/null"
run cat /etc/jffs2/hw.conf
run sh -c "ls /bin /usr/bin /usr/sbin | tr '\n' ' '"

# --- Network tests from the camera's side (wait for Wi-Fi/DHCP first)
sleep 25
run ifconfig wlan0
run route -n
run cat /etc/resolv.conf
for i in 1 2 3; do
  run ping -c 2 -W 2 10.0.0.1
  run ping -c 2 -W 2 $LAPTOP
  run ping -c 2 -W 2 10.0.0.192
  run "$BB" arping -c 2 -I wlan0 $LAPTOP
  run cat /proc/net/arp
  which wget >/dev/null 2>&1 && run wget -q -O - "http://$LAPTOP:8000/hello-from-camera-$i"
  run ifconfig wlan0
  sleep 15
done
run netstat -tln
run ps
log "===== done $(date) ====="
sync
