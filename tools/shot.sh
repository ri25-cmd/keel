#!/bin/bash
# Screenshot a workstation page with the Windows host's Chrome.
#   tools/shot.sh <out.png> [url] [W,H] [ms]
# Pages without a live stream (compare.html) use virtual time, so the shot is taken after
# their data has loaded; the live page (index.html) streams forever, so it uses a wall-clock wait.
OUT=$1; URL=${2:-http://localhost:8080/}; SIZE=${3:-1920,1080}; MS=${4:-4000}
D=$(mktemp -d)
case "$URL" in *compare*) WAIT="--virtual-time-budget=$MS" ;; *) WAIT="--timeout=$MS" ;; esac
timeout 40 "/c/Program Files/Google/Chrome/Application/chrome.exe" --headless=new --disable-gpu --hide-scrollbars \
  --user-data-dir="$(cygpath -w "$D")" --window-size=$SIZE $WAIT --screenshot="$(cygpath -w "$OUT")" "$URL" 2>/dev/null
ls -la "$OUT"
