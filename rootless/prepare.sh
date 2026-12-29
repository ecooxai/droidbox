#!/bin/bash
# Makes an unpacked Android 11 root ready for the no-root engine. usage: rootless/prepare.sh ROOT
# Takes the guest's own programs from where rootless/build.sh put them.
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
# Apps seeing only their own data folders needs mounts
grep -q '^persist.zygote.app_data_isolation=' "$R/system/build.prop" || echo persist.zygote.app_data_isolation=false >> "$R/system/build.prop"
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
# init would show the linker's settings through a bind mount, which there is none of: write them where they are looked for
rm -rf "$R"/linkerconfig/*
sed -i -E 's#(linkerconfig --target) /linkerconfig/bootstrap$#\1 /linkerconfig#; s#^( *chmod 644) /linkerconfig/bootstrap/#\1 /linkerconfig/#; s#^( *copy) /linkerconfig/bootstrap/#\1 /linkerconfig/#; /mount none .*linkerconfig/d' "$rc/init.rc"
cp "${DBX_WORK:-$HOME/droidbox-work}/rootless/${abi/arm64-v8a/arm64}/audio_service" "$R/vendor/bin/hw/android.hardware.audio.service"
# Services that cannot work here are not started: 32-bit ones, and those for hardware, kernel events and the phone network
off=" ueventd wificond vendor.wifi_hal_legacy vendor.ril-daemon vendor.sensors-hal-2-1-mock traced traced_probes traced_perf heapprofd usbd
 vendor.bluetooth-1-1 vendor.gnss-2-1 vendor.power.stats-hal-1-0-mock iorapd mdnsd incidentd storaged "
for f in "$R"/system/etc/init/*.rc "$rc"/*.rc "$R"/vendor/etc/init/*.rc "$R"/vendor/etc/init/hw/*.rc "$R"/system/apex/*/etc/*.rc; do
    [ -f "$f" ] || continue
    names=
    while read -r _ name program _; do
        p=$R${program/#\/apex/\/system\/apex}
        class=$([ -f "$p" ] && od -An -tu1 -j4 -N1 "$p" | tr -d ' ' || echo 0)
        if [ "$class" = 1 ] || [[ "$off" =~ [[:space:]]"$name"[[:space:]] ]]; then names+=" $name "; fi
    done < <(grep -E '^service ' "$f")
    [ -n "$names" ] || grep -q '# by droidbox$' "$f" || continue
    awk -v names="$names" '{ print } $1 == "service" && index(names, " " $2 " ") { print "    disabled # by droidbox" }' \
        <(grep -v '# by droidbox$' "$f") > "$f.new"
    cat "$f.new" > "$f"; rm "$f.new"
done
# Others wait for what is declared here and does not come
rm -f "$R"/vendor/etc/vintf/manifest/android.hardware.{sensors,gnss,wifi,power.stats}@*.xml
# netd talks to these through a pipe and gives up without an answer; the phone has its own firewall
for t in iptables-restore ip6tables-restore; do
    rm -f "$R/system/bin/$t"
    printf "%s\n" "#!/system/bin/sh" 'while read -r l; do case $l in "#PING") echo "$l" ;; esac; done' > "$R/system/bin/$t"
    chmod 755 "$R/system/bin/$t"
done
