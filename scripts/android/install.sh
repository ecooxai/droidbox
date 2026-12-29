#!/bin/bash
# install.sh SERIAL ARCH: stops the guest, puts the built root on the emulator, and empties the guest's data
cd "${DBX_WORK:-$HOME/droidbox-work}"; A="sdk/platform-tools/adb -s $1"
$A shell "pkill -TERM droidbox-enter; while pidof droidbox-enter >/dev/null; do sleep .3; done; grep -q droidbox /proc/mounts && { echo still mounted; exit 1; }; rm -rf /data/droidbox; mkdir -p /data/droidbox/rootfs" || exit 1
$A exec-in "tar -x -C /data/droidbox/rootfs" < android/$2/root.tar
$A shell "while pidof tar >/dev/null; do sleep .2; done; ls -d /data/droidbox/rootfs/system/lib64/libdroidbox_netd.so"
