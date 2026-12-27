#!/bin/bash
# Development run: window on $DISPLAY (default :100), Android in a container, adb on 127.0.0.1:$ADB_PORT.
set -euo pipefail
. "$(dirname "$0")/env.sh"
export DISPLAY=${DISPLAY_OVERRIDE:-:100}
RUN=$DBX_WORK/run; DATA=${DATA:-$DBX_WORK/data}; ADB_PORT=${ADB_PORT:-5555}
W=${W:-1280}; H=${H:-720}; GPU=${GPU:-guest}
mkdir -p "$RUN" "$DATA"
docker rm -f droidbox >/dev/null 2>&1 || true
[ -f "$RUN/window.pid" ] && kill "$(cat "$RUN/window.pid")" 2>/dev/null || true
DROIDBOX_FPS=1 setsid "$DBX_WORK/host/bin/droidbox-window" "$RUN" > "$RUN/window.log" 2>&1 &
echo $! > "$RUN/window.pid"
docker run -itd --privileged --name droidbox -v "$DATA:/data" -v "$RUN:/dev/droidbox" \
    -p "127.0.0.1:$ADB_PORT:5555" droidbox:dev \
    androidboot.redroid_width=$W androidboot.redroid_height=$H androidboot.redroid_dpi=${DPI:-160} \
    androidboot.redroid_gpu_mode=$GPU androidboot.use_memfd=1 >/dev/null
T0=$(date +%s)
while [ $(($(date +%s) - T0)) -lt 90 ]; do
    [ "$(docker exec droidbox getprop sys.boot_completed 2>/dev/null)" = 1 ] && { echo "booted in $(($(date +%s) - T0)) s"; exit 0; }
    sleep 0.5
done
echo "Android did not finish starting" >&2; exit 1
