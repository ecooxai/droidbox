#!/bin/bash
# ci_linux.sh PACKAGE OUT: starts a droidbox package on a machine without a screen and looks at the result.
set -uo pipefail
P=$(realpath "$1"); mkdir -p "$2"; O=$(realpath "$2"); fail=0
check() { if [ "$2" = 0 ]; then echo "PASS $1"; else echo "FAIL $1"; fail=1; fi; }
export DISPLAY=:99 DROIDBOX_DATA=$PWD/data DROIDBOX_RUN=$PWD/run
Xvfb :99 -screen 0 1400x900x24 > "$O/xvfb.log" 2>&1 &
pulseaudio --start --exit-idle-time=-1; pactl load-module module-null-sink sink_name=out; pactl set-default-sink out
sleep 2
time "$P/droidbox" start; check start $?
sh() { "$P/droidbox" shell "$@"; }
sleep 15; import -window root "$O/home.png"
sh getprop ro.product.cpu.abilist; sh uname -m; sh getprop ro.boot.redroid_gpu_mode
sh dumpsys SurfaceFlinger | grep -m1 GLES
[ "$(sh getprop ro.product.cpu.abi | tr -d '\r')" = arm64-v8a ]; check "arm64 guest" $?
sh pm list packages | grep -q org.mozilla.fenix; check "Firefox is there" $?
docker stats --no-stream | tee "$O/idle.txt"
sh am start -a android.intent.action.VIEW -d https://example.com org.mozilla.fenix
sleep 25; import -window root "$O/firefox.png"
sh pidof org.mozilla.fenix > /dev/null; check "Firefox runs" $?
timeout 10 parec -d out.monitor --rate=48000 > "$O/sound.raw" &
sh "am start -a android.settings.SOUND_SETTINGS" ; sh cmd media_session volume --stream 3 --set 10 >/dev/null
pactl list short sink-inputs; wait %3 2>/dev/null
n=$(sh "logcat -d -b crash | grep -c 'FATAL\|signal '" | tr -dc 0-9); echo "crashes: $n"; sh logcat -d -b crash > "$O/crash.txt"
[ "${n:-0}" = 0 ]; check "no crashes" $?
sh logcat -d > "$O/logcat.txt"; cp run/*.log "$O/"; dmesg 2>/dev/null | tail -50 > "$O/dmesg.txt"
"$P/droidbox" stop; check stop $?
exit $fail
