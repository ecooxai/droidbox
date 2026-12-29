#!/bin/bash
# in.sh COMMAND: runs a command as root in the guest, from the host's side
cd "${DBX_WORK:-$HOME/droidbox-work}"; timeout ${T:-20} sdk/platform-tools/adb -s ${H:-emulator-5580} shell "i=\$(for q in \$(pgrep -f second_stage); do [ \"\$(readlink /proc/\$q/ns/mnt)\" != \"\$(readlink /proc/1/ns/mnt)\" ] && echo \$q && break; done); nsenter -t \$i -m -n -u -- /system/bin/sh -c '$1'"
