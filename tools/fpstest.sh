#!/bin/sh
# Measure both camera streams at once for a given day frame rate.
# Usage: fpstest.sh FPS|- [SECONDS] [STREAMS]   ("-" leaves the frame rate alone; STREAMS default "vs0 vs1")
FPS=$1; SECS=${2:-15}; STREAMS=${3:-"vs0 vs1"}
CAM=10.0.0.140
DIR=$(mktemp -d)
cd "$(dirname "$0")/.." || exit 1
if [ "$FPS" != "-" ]; then
  python3 -I tools/camsh.py "sed -i 's/ dayfps=[0-9]*//' /tmp/camlab.video; sed -i 's/\$/ dayfps=$FPS/' /tmp/camlab.video" --timeout 10 >/dev/null
  sleep 6
fi
for s in $STREAMS; do
  timeout $((SECS + 15)) ffmpeg -hide_banner -loglevel error -rtsp_transport tcp -i rtsp://$CAM:554/$s \
    -an -c copy -t "$SECS" -f mpegts -y "$DIR/$s.ts" 2> "$DIR/$s.err" &
done
wait
for s in $STREAMS; do
  frames=$(ffprobe -hide_banner -loglevel error -select_streams v -count_frames -show_entries stream=nb_read_frames -of default=nw=1:nk=1 "$DIR/$s.ts" 2>/dev/null | grep -m1 "^[0-9]")
  errs=$(ffmpeg -hide_banner -loglevel error -i "$DIR/$s.ts" -f null - 2>&1 | grep -c "error while decoding")
  gaps=$(ffprobe -hide_banner -loglevel error -select_streams v -show_entries packet=pts_time -of csv=p=0 "$DIR/$s.ts" 2>/dev/null \
    | awk 'NR>1{d=$1-p; if(d>0.25) g++} {p=$1} END{print g+0}')
  frames=${frames:-0}
  echo "dayfps=$FPS $s: $frames frames in ${SECS}s ($(awk "BEGIN{printf \"%.1f\", $frames/$SECS}") fps), gaps>0.25s: $gaps, decode errors: $errs"
done
rm -rf "$DIR"
