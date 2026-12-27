#!/bin/bash
# Development run: window on $DISPLAY (default :100), Android in a container, adb on 127.0.0.1:$ADB_PORT.
set -euo pipefail
. "$(dirname "$0")/env.sh"
export DISPLAY=${DISPLAY_OVERRIDE:-:100}
RUN=$DBX_WORK/run; DATA=${DATA:-$DBX_WORK/data}; ADB_PORT=${ADB_PORT:-5555}
W=${W:-1280}; H=${H:-720}; GPU=${GPU:-guest}
mkdir -p "$RUN" "$DATA"
docker rm -f droidbox >/dev/null 2>&1 || true

# start NAME PROGRAM ARGS...: replaces the one from the previous run
start() {
    local name=$1 pid; shift
    if [ -f "$RUN/$name.pid" ]; then
        pid=$(cat "$RUN/$name.pid")
        # A rebuilt program's old process shows " (deleted)" after its path.
        case $(readlink "/proc/$pid/exe" 2>/dev/null) in "$(readlink -f "$1")"*) kill "$pid"; sleep 0.3 ;; esac
    fi
    setsid "$@" > "$RUN/$name.log" 2>&1 < /dev/null &
    echo $! > "$RUN/$name.pid"
}
if [ "$GPU" = host ]; then
    # Apps run under their own uids, so the sockets must be open to all of them.
    umask 0
    rm -f "$RUN/gpu.sock" "$RUN/venus.sock"
    start gpu "$DBX_WORK/host/bin/droidbox-gpu" "$RUN"
    export LD_LIBRARY_PATH=$DBX_WORK/host/lib/x86_64-linux-gnu VKR_DEBUG=host_ptr
    start venus "$DBX_WORK/host/bin/virgl_test_server" --venus --multi-clients --no-fork --no-virgl \
        --socket-path "$RUN/venus.sock"
    unset LD_LIBRARY_PATH VKR_DEBUG
    umask 022
    for _ in $(seq 50); do [ -S "$RUN/gpu.sock" ] && [ -S "$RUN/venus.sock" ] && break; sleep 0.1; done
    [ -S "$RUN/gpu.sock" ] && [ -S "$RUN/venus.sock" ] || { echo "GPU services did not start, see $RUN" >&2; exit 1; }
fi
start audio "$DBX_WORK/host/bin/droidbox-audio" "$RUN"
start camera "$DBX_WORK/host/bin/droidbox-camera" "$RUN"
export DROIDBOX_FPS=1
start window "$DBX_WORK/host/bin/droidbox-window" "$RUN"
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
