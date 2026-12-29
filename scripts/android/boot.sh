#!/bin/bash
# boot.sh SERIAL ARCH [androidboot args]: starts the guest on an emulator; ends at boot, at a crash loop or after 75 s
here=$(cd "$(dirname "$0")" && pwd); H=$1; cd "${DBX_WORK:-$HOME/droidbox-work}"; A=sdk/platform-tools/adb; S="timeout 20 $A -s $1"; G="timeout 4 $A -s 127.0.0.1:5565"; ARCH=$2; shift 2
$A disconnect 127.0.0.1:5565 >/dev/null 2>&1
$S shell "pkill -TERM droidbox-enter; for i in 1 2 3 4 5 6 7 8 9 10; do pidof droidbox-enter >/dev/null || break; sleep .5; done; dmesg -C"
$S push android/$ARCH/droidbox-enter /data/droidbox/ >/dev/null 2>&1
$S shell "mkdir -p /data/droidbox/data /data/droidbox/run; chmod 777 /data/droidbox/run; cd /data/droidbox; nohup setsid ./droidbox-enter /data/droidbox/root.img /data/droidbox/data /data/droidbox/run androidboot.redroid_width=1280 androidboot.redroid_height=720 androidboot.redroid_dpi=160 androidboot.redroid_gpu_mode=${GPU:-guest} androidboot.use_memfd=1 $* > enter.log 2>&1 < /dev/null &"
$S forward tcp:5565 tcp:5565 >/dev/null; t=$SECONDS; r="no boot in 75 s"
while [ $((SECONDS-t)) -lt 75 ]; do sleep 1
  $S shell pidof droidbox-enter >/dev/null || { r="guest ended early"; break; }
  timeout 4 $A connect 127.0.0.1:5565 >/dev/null 2>&1
  [ "$($G shell getprop sys.boot_completed 2>/dev/null)" = 1 ] && { r="guest booted"; break; }
  [ "$($S shell "dmesg | grep -c \"Service 'zygote' (pid [0-9]*) received\"" | tr -dc 0-9)" -ge 3 ] && { r="zygote crash loop"; break; }
done; echo "$r after $((SECONDS-t)) s"; $S shell cat /data/droidbox/enter.log; T=15 H=$H "$here/in.sh" "logcat -d -b all" > android/logcat.txt 2>&1; wc -l < android/logcat.txt
