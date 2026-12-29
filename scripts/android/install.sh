#!/bin/bash
# install.sh SERIAL ARCH [fresh]: stops the guest and puts the built root on the emulator; fresh: empties the guest's data
cd "${DBX_WORK:-$HOME/droidbox-work}"; A="sdk/platform-tools/adb -s $1"
$A shell "pkill -TERM droidbox-enter; while pidof droidbox-enter >/dev/null; do sleep .3; done; mkdir -p /data/droidbox"
[ "${3:-}" = fresh ] && $A shell "rm -rf /data/droidbox/data /data/droidbox/data-*"
$A push android/$2/root.img /data/droidbox/ | tail -1
