#!/bin/bash
# Screenshot the workstation (Windows host Chrome).  tools/shot.sh <out.png> [url] [WxH]
OUT=$1; URL=${2:-http://localhost:8080/}; SIZE=${3:-1920,1080}
D=$(mktemp -d)
timeout 25 "/c/Program Files/Google/Chrome/Application/chrome.exe" --headless=new --disable-gpu --hide-scrollbars \
  --user-data-dir="$(cygpath -w "$D")" --window-size=$SIZE --timeout=${SHOT_MS:-9000} --screenshot="$(cygpath -w "$OUT")" "$URL" 2>/dev/null
ls -la "$OUT"
