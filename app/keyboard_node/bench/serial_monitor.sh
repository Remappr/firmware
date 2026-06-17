#!/usr/bin/env bash
# Live serial monitor + input decoder for the Tier 0 HIL bench build.
#
# Streams the ST-LINK VCP, strips ANSI colour, and annotates each raw
# `input:` line with a human label (encoder direction / which key), so you can
# watch the EC11 + ALPS in real time.
#
# Usage:  ./serial_monitor.sh [port] [baud]      (defaults: /dev/ttyACM0 115200)
# Stop:   Ctrl-C
#
# Only ONE process may read the port at a time — close any other monitor first.
set -u

PORT="${1:-/dev/ttyACM0}"
BAUD="${2:-115200}"

if [ ! -e "$PORT" ]; then
	echo "error: $PORT not found (is the board plugged in?)" >&2
	exit 1
fi

stty -F "$PORT" "$BAUD" raw -echo 2>/dev/null

echo ">>> monitoring $PORT @ $BAUD — Ctrl-C to stop <<<"

cat "$PORT" \
  | sed -u 's/\x1b\[[0-9;]*m//g' \
  | awk '
    function key(c) {
      if (c==103) return "UP";    if (c==108) return "DOWN";
      if (c==105) return "LEFT";  if (c==106) return "RIGHT";
      if (c==28)  return "ENTER/center";
      if (c==57)  return "SPACE/EC11-push";
      return "key(" c ")";
    }
    {
      if (match($0, /type=([0-9]+) code=([0-9]+) val=(-?[0-9]+)/, m)) {
        t=m[1]; c=m[2]; v=m[3]; tag="";
        if (t==2 && c==8)  tag = (v>0 ? "ENC CW  (bri+)" : "ENC CCW (bri-)");
        else if (t==1)     tag = key(c) " " (v!=0 ? "DOWN" : "UP");
        print $0 "   <<< " tag;
      } else {
        print $0;
      }
      fflush();
    }'
