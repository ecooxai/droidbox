#!/bin/bash
# app.sh SERIAL APK [keep]: installs the app as a user would and starts it, on a phone whose adb may be root.
# Without `keep` the app's data is cleared first. Ends when Android is up in it, or after 100 s.
set -u; H=$1; APK=$2; P=com.droidbox.app
A=${DBX_WORK:-$HOME/droidbox-work}/sdk/platform-tools/adb; S="timeout 60 $A -s $H"; G="timeout 4 $A -s 127.0.0.1:5565"
t=$SECONDS; say() { echo "$((SECONDS-t)) s: $*"; }
$A disconnect 127.0.0.1:5565 >/dev/null 2>&1
$S shell "touch /data/data/$P/files/run/stop 2>/dev/null; pkill -TERM -x droidbox-enter; for i in \$(seq 60); do pidof droidbox-enter libdroidbox-enter.so >/dev/null || break; sleep .25; done; am force-stop $P"
say "installing: $(timeout 110 $A -s $H install -r "$APK" 2>&1 | tail -1)"
[ "${3:-}" = keep ] || say "clearing data: $($S shell pm clear $P)"
for p in CAMERA RECORD_AUDIO POST_NOTIFICATIONS; do $S shell pm grant $P android.permission.$p; done
$S shell am start -n $P/.MainActivity >/dev/null; f=/data/data/$P/files
until $S shell "[ -f $f/start.sh ] && [ -f $f/version ]"; do sleep 1; $S shell pidof $P >/dev/null || { say "the app crashed"; $S shell "logcat -d -b crash | tail -20"; exit 1; }; [ $((SECONDS-t)) -gt 90 ] && { say "never unpacked"; exit 1; }; done
say "unpacked"; $S shell "sh $f/start.sh"; $S forward tcp:5565 tcp:5565 >/dev/null; b=$SECONDS
while [ $((SECONDS-b)) -lt 75 ]; do sleep 1; timeout 4 $A connect 127.0.0.1:5565 >/dev/null 2>&1
  [ "$($G shell getprop sys.boot_completed 2>/dev/null)" = 1 ] && { say "Android is up, $((SECONDS-b)) s after its start"; exit 0; }
  $S shell pidof libdroidbox-enter.so >/dev/null || { say "Android ended"; $S shell cat $f/log.txt; exit 1; }
done; say "Android did not come up"; $S shell cat $f/log.txt; exit 1
