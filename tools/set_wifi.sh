#!/bin/bash
# Move the camera to another Wi-Fi network.
#
# Asks for the network name and password (the password is not shown), saves them to
# Factory/wifi.txt on the camera's SD card, and reboots the camera so it joins that network.
# If the camera can't connect within ~2 minutes it falls back to its previous network.
# Nothing is written to the camera's flash; delete Factory/wifi.txt to undo.
#
# Usage: tools/set_wifi.sh [camera-ip]      (needs the camera's dev shell, port 2323)
set -euo pipefail
CAM=${1:-10.0.0.140}
cd "$(dirname "$0")"

echo "Camera: $CAM"
echo "The camera only supports 2.4 GHz Wi-Fi."
read -r -p "Network name (SSID): " SSID
read -r -s -p "Password: " PSWD; echo
read -r -s -p "Password again: " PSWD2; echo

[ -n "$SSID" ] || { echo "No network name given."; exit 1; }
[ "$PSWD" = "$PSWD2" ] || { echo "The passwords don't match."; exit 1; }
case "$PSWD$SSID" in
  *\;*|*\"*) echo "The camera's Wi-Fi scripts can't handle ; or \" in the name or password."; exit 1 ;;
esac
case "$PSWD" in
  *=*) echo "The camera's Wi-Fi scripts can't handle = in the password."; exit 1 ;;
esac
if [ -n "$PSWD" ] && { [ ${#PSWD} -lt 8 ] || [ ${#PSWD} -gt 63 ]; }; then
  echo "A WPA password is 8 to 63 characters long."; exit 1
fi

TMP=$(mktemp)
chmod 600 "$TMP"
trap 'rm -f "$TMP"' EXIT
printf 'ssid=%s\npswd=%s\n' "$SSID" "$PSWD" > "$TMP"

python3 -I push.py "$TMP" /mnt/Factory/wifi.txt --mode 600 --host "$CAM" >/dev/null
echo "Saved on the camera's SD card."

read -r -p "Reboot the camera now to join \"$SSID\"? [y/N] " yn
if [ "${yn,,}" = "y" ]; then
  python3 -I camsh.py 'sync; (sleep 2; reboot) &' --host "$CAM" --timeout 10 >/dev/null || true
  echo "Rebooting. Give it about a minute. If \"$SSID\" doesn't work, it returns to its previous"
  echo "network after about two minutes more."
else
  echo "It will join \"$SSID\" at the next reboot."
fi
