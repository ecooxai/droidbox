#!/bin/bash
# Makes an unpacked Android 11 root ready for the no-root engine. usage: rootless/prepare.sh ROOT
set -euo pipefail
R=${1:?usage: prepare.sh ROOT}
[ -x "$R/system/bin/init" ] || { echo "$R is not an Android root" >&2; exit 1; }
# The modules under the names that apexd would mount them with; not links, since zygote checks the real paths
module() { # FOLDER NAME
    [ -d "$R/system/apex/$1" ] || return 0
    [ ! -L "$R/system/apex/$2" ] || rm "$R/system/apex/$2"
    [ ! -d "$R/system/apex/$2" ] || rmdir "$R/system/apex/$2" # an empty one by init
    mv "$R/system/apex/$1" "$R/system/apex/$2"
}
module com.android.art.debug com.android.art
module com.android.vndk.current com.android.vndk.v30
# Kernel settings that init checks; see g_own_settings in engine.c
mkdir -p "$R"/proc/sys/{kernel,vm}
echo 0 > "$R/proc/sys/kernel/kptr_restrict"
echo 32 > "$R/proc/sys/vm/mmap_rnd_bits"
echo 16 > "$R/proc/sys/vm/mmap_rnd_compat_bits"
# 64-bit only: the engine has no 32-bit side, and each phone process counts
sed -i -E 's/^(ro\.(vendor\.)?product\.cpu\.abilist)=.*/\1=ABI64/; s/^(ro\.(vendor\.)?product\.cpu\.abilist32)=.*/\1=/; s/^(ro\.(vendor\.)?product\.cpu\.abilist64)=.*/\1=ABI64/; s/^ro\.zygote=.*/ro.zygote=zygote64/' \
    "$R/system/build.prop" "$R/vendor/build.prop" "$R/vendor/default.prop"
case $(od -An -tu2 -j18 -N2 "$R/system/bin/init" | tr -d ' ') in 62) abi=x86_64 ;; 183) abi=arm64-v8a ;; *) echo "unknown processor" >&2; exit 1 ;; esac
sed -i "s/=ABI64\$/=$abi/" "$R/system/build.prop" "$R/vendor/build.prop"
rc=$R/system/etc/init/hw
[ -f "$rc/init.zygote64.rc" ] || sed '/^service zygote_secondary/,$d' "$rc/init.zygote64_32.rc" > "$rc/init.zygote64.rc"
chmod 644 "$rc/init.zygote64.rc" # init skips files that others may write
# No 32-bit programs, and no kernel events of devices to wait for
sed -i -E '/^on .*abilist32=\*/,/^ *exec_start boringssl_self_test.*32/d; /^ *start ueventd$/d' "$rc/init.rc"
[ ! -f "$R/vendor/etc/init/boringssl_self_test.rc" ] || sed -i -E '/^on .*abilist32=\*/,/^ *exec_start .*32/d' "$R/vendor/etc/init/boringssl_self_test.rc"
# The kernel's network programs need root. Say that they are loaded, as netd waits for that.
cat > "$R/system/etc/init/bpfloader.rc" <<'RC'
on late-fs
    setprop bpf.progs_loaded 1
RC
chmod 644 "$R/system/etc/init/bpfloader.rc"
# The engine provides these; programs look whether they are there before they open them
mkdir -p "$R/dev/binderfs"
for b in binder hwbinder vndbinder; do : > "$R/dev/binderfs/$b"; ln -sfn "/dev/binderfs/$b" "$R/dev/$b"; done
