#!/bin/bash
# Makes an unpacked Android 11 root ready for the no-root engine. usage: rootless/prepare.sh ROOT
set -euo pipefail
R=${1:?usage: prepare.sh ROOT}
[ -x "$R/system/bin/init" ] || { echo "$R is not an Android root" >&2; exit 1; }
# The modules under the names that apexd would mount them with
ln -sfn com.android.art.debug "$R/system/apex/com.android.art"
ln -sfn com.android.vndk.current "$R/system/apex/com.android.vndk.v30"
# Kernel settings that init checks; see g_own_settings in engine.c
mkdir -p "$R"/proc/sys/{kernel,vm}
echo 0 > "$R/proc/sys/kernel/kptr_restrict"
echo 32 > "$R/proc/sys/vm/mmap_rnd_bits"
echo 16 > "$R/proc/sys/vm/mmap_rnd_compat_bits"
