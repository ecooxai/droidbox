#!/bin/bash
# [MEDIA_JAR=JAR MEDIA_FILE=FILE] ci_noroot.sh APK OUT [APP.apk]: boots the Android 11 of the no-root app on a Linux machine of the same processor, as an ordinary user.
# Shows that the engine and the guest work there. The app itself, its window and the phone's GPU are not part of this.
set -uo pipefail
APK=$(realpath "$1"); mkdir -p "$2"; O=$(realpath "$2"); APP=${3:+$(realpath "$3")}; W=$(mktemp -d "$O/run.XXXX"); R=$W/r; fail=0; D=127.0.0.1:5566
check() { if [ "$2" = 0 ]; then echo "PASS $1"; else echo "FAIL $1"; fail=1; fi; }
mkdir "$R"; unzip -p "$APK" assets/root.tgz | tar -xz -C "$R"; unzip -p "$APK" 'lib/*/libdroidbox-engine.so' > "$W/engine"; chmod +x "$W/engine"
# As the app does: what the guest learns of the network
mkdir -p "$R"/dev/{droidbox,socket}
i=$(ip -4 route show default | sed -n 's/.* dev \([^ ]*\).*/\1/p' | head -1)
{ echo "interface $i"; echo "address $(ip -4 -o addr show dev "$i" | awk '{print $4; exit}')"; echo "dns $(sed -n 's/^nameserver //p' /etc/resolv.conf | head -1)"; echo unmetered; } > "$R/dev/droidbox/network"
: > "$R/dev/kmsg"
S=$W/the-phones-own-folder-Downloads; mkdir "$S"; echo from-phone > "$S/a.txt"; ln -s "$S" "$R/dev/droidbox/downloads"
procs() { for p in /proc/[0-9]*; do [ "$(readlink "$p/exe" 2>/dev/null)" = "$W/engine" ] && echo "${p#/proc/}"; done; }
finish() { local l; l=$(procs); [ -z "$l" ] || kill -9 $l; adb disconnect $D > /dev/null 2>&1; rm -rf "$W"; }
trap finish EXIT
# The zygote ends itself over files it does not know, such as a pipe of the CI's runner that each program there gets
(cd "$R" && for f in /proc/self/fd/*; do f=${f##*/}; [ "$f" -le 2 ] || eval "exec $f>&-"; done; exec env -i PATH=/system/bin:/vendor/bin SELINUX_STARTED_AT=1 "$W/engine" 0 "$R" /system/bin/init init second_stage androidboot.hardware=redroid \
    androidboot.redroid_width=720 androidboot.redroid_height=1280 androidboot.redroid_dpi=320 androidboot.redroid_gpu_mode=guest) > "$O/init.txt" 2>&1 &
t0=$SECONDS; g() { timeout 60 adb -s $D shell "$@" | tr -d '\r'; }
until [ "$(timeout 5 adb connect $D > /dev/null 2>&1; timeout 5 adb -s $D shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ] || [ $((SECONDS - t0)) -gt 180 ]; do sleep 1; done
[ "$(g getprop sys.boot_completed)" = 1 ]; check "boot ($((SECONDS - t0)) s)" $?
timeout 5 adb -s $D root; for i in 1 2 3 4 5 6 7 8; do sleep 1; adb disconnect $D > /dev/null 2>&1; timeout 5 adb connect $D > /dev/null; [ "$(timeout 5 adb -s $D shell id -u | tr -d '\r')" = 0 ] && break; done; [ "$(g id -u)" = 0 ]; check "adb root" $?
g 'getprop ro.product.cpu.abi; uname -m; getprop ro.build.version.release'
g 'echo from-guest > /sdcard/Download/b.txt; mkdir /sdcard/Download/d; mv /sdcard/Download/b.txt /sdcard/Download/d/; echo x > /sdcard/x.txt'
[ "$(g cat /sdcard/Download/a.txt)$(cat "$S/d/b.txt")" = from-phonefrom-guest ]; check "shared Downloads" $?
[ "$(g 'cd /sdcard/Download/d; /system/bin/pwd; cd /data/media/0; /system/bin/pwd' | tr '\n' ' ')" = "/storage/emulated/0/Download/d /storage/emulated/0 " ] && [ "$(cat "$R/data/media/0/x.txt")" = x ]; check "paths of shared storage" $?
g dumpsys mount | grep -q 'type=EMULATED.*state=MOUNTED'; check "shared storage is there" $?
g settings put global device_provisioned 1; sleep 20
# A program that does not end shows a fault of the engine: say where it waits
(timeout 20 adb -s $D shell screencap -p /data/local/tmp/s.png) & sleep 8
for p in $(procs); do if tr '\0' ' ' < "/proc/$p/cmdline" | grep -q 'bin/screencap'; then
    echo "HANGS screencap $p"; grep -E 'State|SigBlk|SigPnd|ShdPnd|Threads' "/proc/$p/status"
    for t in /proc/$p/task/*; do echo "$(cat "$t/comm") $(cat "$t/wchan") $(cat "$t/syscall")"; done
    cp "/proc/$p/maps" "$O/hang.maps"; sudo gdb -p "$p" -batch -ex 'thread apply all info registers pc lr sp x0 x1 x2 x3 x8' -ex 'thread apply all x/160gx $sp' > "$O/hang.txt" 2>&1
fi; done; wait %2 2>/dev/null
g screencap -p /data/local/tmp/s.png; timeout 20 adb -s $D pull /data/local/tmp/s.png "$O/home.png"
g dumpsys activity activities | grep -m1 -E 'mResumedActivity|ResumedActivity'
ticks() { for p in $(procs); do sed 's/.*) //' "/proc/$p/stat" 2>/dev/null; done | awk '{s += $12 + $13} END {print s}'; }
a=$(ticks); sleep 10; b=$(ticks)
for p in $(procs); do awk '/^Pss:/{print $2}' "/proc/$p/smaps_rollup" 2>/dev/null; done | awk -v c=$(((b - a) / 10)) '{s += $1} END {print "idle: " c "% CPU, " NR " processes, " int(s / 1024) " MB"}' | tee "$O/idle.txt"
g ping -c1 -W3 "$(ip -4 route show default | awk '{print $3; exit}')" | tail -2
g service list | grep -E 'media\.(player|codec|audio_flinger|camera)|drm'
g logcat -d | grep -E 'CANNOT LINK|Timeout of broadcast' | cut -c1-200 | sort -u -k6 | head
if [ -n "${MEDIA_JAR:-}" ]; then # MediaTest.java and a file to play
    timeout 60 adb -s $D push "$MEDIA_JAR" /data/local/tmp/t.jar; timeout 60 adb -s $D push "$MEDIA_FILE" /data/local/tmp/t.mp4
    g CLASSPATH=/data/local/tmp/t.jar app_process / MediaTest /data/local/tmp/t.mp4 | tee "$O/media.txt"
    grep -q 'MEDIA OK' "$O/media.txt"; check "media player" $?
    before=$(g dumpsys --pid media.resource_manager | tr -dc 0-9)
    g service call media.resource_manager 8 i32 1; sleep 2
    after=$(g dumpsys --pid media.resource_manager | tr -dc 0-9); echo "media server: $before, then $after"
    [ -n "$before" ] && [ "$before" = "$after" ]; check "media server lives after a newer call" $?
fi
if [ -n "$APP" ]; then
    timeout 120 adb -s $D install "$APP"; check "install an app" $?
    pkg=$(g pm list packages -3 | head -1 | sed 's/package://')
    g am start -a android.intent.action.VIEW -d https://example.com "$pkg"; sleep 25
    [ "$(g dumpsys activity processes | grep -c "ProcessRecord.*:$pkg/")" -gt 0 ]; check "$pkg runs" $?
    g screencap -p /data/local/tmp/s.png; timeout 20 adb -s $D pull /data/local/tmp/s.png "$O/app.png"
fi
n=$(g 'logcat -d -b crash' | tee "$O/crash.txt" | grep -c 'FATAL\|signal '); echo "crashes: $n"; [ "$n" = 0 ]; check "no crashes" $?
timeout 30 adb -s $D logcat -d > "$O/logcat.txt"
[ "$(grep -c 'storaged not found' "$O/logcat.txt")" -lt 3 ]; check "nothing is looked for each second" $?
exit $fail
