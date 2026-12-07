#!/bin/sh
# camlab: local-only startup for the YIIOT CB201 (Anyka AK3918EV200), run by the stock
# /usr/sbin/service.sh from the SD card in place of the cloud app. Nothing is written to flash.
#
# Gives:  rtsp://CAMERA:554/vs0 (1280x720)  rtsp://CAMERA:554/vs1 (640x480)
#         http://CAMERA:8080/api?cmd=status|move|stop|step|speed|light|irled|filter|mode  (camd)
#         http://CAMERA:8080/cgi-bin/ctl?cmd=left|right|up|down|day|night|...  (older interface)
# Dev mode: create an empty file Factory/devmode on the card to also get a root shell on port 2323.
# Wi-Fi:    Factory/wifi.txt with lines "ssid=NAME" and "pswd=PASSWORD" joins that network instead of
#           the one saved in the camera (2.4 GHz only; the password can't contain ; = or ").
#           If it can't connect within ~2 minutes it falls back to the saved network.
#           Delete the file to go back permanently. Nothing is written to flash either way.

D=$(cd "$(dirname "$0")" 2>/dev/null && pwd)
[ -d "$D/custom" ] || D=/mnt/Factory
L=/tmp/camlab.log
log() { echo "$(date '+%H:%M:%S') $*" >> "$L"; }

# 1) Settings in RAM: copy /etc/jffs2 to RAM, unpack the sensor settings the video server needs
#    (sensor.tgz), and mount the copy over /etc/jffs2. Everything below, including the stock Wi-Fi
#    scripts, then sees the RAM copy, so nothing is ever written to flash.
mkdir -p /tmp/jffs2
cp -a /etc/jffs2/. /tmp/jffs2/
( cd /tmp/jffs2 && tar xzf sensor.tgz )
# Local DNS only (stock list includes hardcoded servers abroad).
echo "nameserver 10.0.0.1" > /tmp/jffs2/resolv.conf
mount --bind /tmp/jffs2 /etc/jffs2
log "jffs2 overlay mounted"

# 2) Wi-Fi network from the SD card, if Factory/wifi.txt exists (else the camera's saved one).
INI=/tmp/jffs2/anyka_cfg.ini
cp "$INI" /tmp/anyka_cfg.saved
set_wireless() {  # $1 = ssid, $2 = password: rewrite the [wireless] section of the RAM copy
  awk -v s="$1" -v p="$2" '
    /^\[/ { sec = $0 }
    sec == "[wireless]" && /^ssid[ \t]*=/     { print "ssid                 = " s; next }
    sec == "[wireless]" && /^password[ \t]*=/ { print "password=" p; next }
    { print }' "$INI" > /tmp/anyka_cfg.new && cat /tmp/anyka_cfg.new > "$INI" && rm -f /tmp/anyka_cfg.new
}
WIFI_OVERRIDE=""
if [ -f "$D/wifi.txt" ]; then
  W_SSID=$(sed -n 's/\r$//; s/^ssid=//p' "$D/wifi.txt" | head -1)
  W_PSWD=$(sed -n 's/\r$//; s/^pswd=//p' "$D/wifi.txt" | head -1)
  if [ -n "$W_SSID" ]; then
    set_wireless "$W_SSID" "$W_PSWD"
    WIFI_OVERRIDE=1
    log "wifi: using network from wifi.txt: $W_SSID"
  fi
fi

# 3) Wi-Fi (stock scripts), and close the stock firmware's open doors:
#    rc.local starts an FTP server with read/write access to / and no password.
/usr/sbin/net_manage.sh &
killall tcpsvd ftpd telnetd 2>/dev/null
log "stock ftp/telnet stopped"

# 4) White light driver (stock module), then camd: pan/tilt, white light, IR LEDs, IR filter
#    and the control API on port 8080. camd sets day defaults at start (IR off, filter in).
lsmod | grep -q wl_pwm || insmod /usr/modules/wl_pwm.ko
export LD_LIBRARY_PATH=$D/custom/lib
(
  while true; do
    "$D/custom/camd"
    log "camd exited, restarting"
    sleep 2
  done
) &

# 5) Optional root shell for development.
if [ -f "$D/devmode" ]; then
  "$D/custom/busybox" telnetd -p 2323 -l /bin/sh
  log "devmode: telnet on 2323"
fi

# 6) Wait for an address, then keep the camera off the internet: drop the default route,
#    so it can only reach devices on the local network.
wait_for_ip() {
  i=0
  while [ $i -lt 60 ]; do
    ifconfig wlan0 2>/dev/null | grep -q "inet addr" && return 0
    sleep 2; i=$((i+1))
  done
  return 1
}
if ! wait_for_ip && [ -n "$WIFI_OVERRIDE" ]; then
  # The network from wifi.txt didn't work: go back to the camera's saved one.
  log "wifi: no connection to $W_SSID after 2 minutes, falling back to the saved network"
  cat /tmp/anyka_cfg.saved > "$INI"
  killall net_manage.sh wifi_run.sh wpa_supplicant udhcpc 2>/dev/null
  sleep 2
  /usr/sbin/net_manage.sh &
  wait_for_ip
fi
sleep 5
route del default 2>/dev/null
log "network up, default route removed: $(ifconfig wlan0 | grep 'inet addr')"

# 7) Video server, restarted if it ever exits.
(
  while true; do
    "$D/custom/rtsp" > /tmp/rtsp.log 2>&1
    log "rtsp exited, restarting"
    sleep 5
  done
) &

# 8) The stock DHCP client re-adds the default route on lease renewal; keep removing it.
(
  while true; do
    sleep 60
    route -n | grep -q "^0.0.0.0" && route del default 2>/dev/null && log "default route removed again"
  done
) &

log "startup complete"
