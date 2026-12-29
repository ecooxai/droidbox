#!/bin/bash
# Makes an unpacked Android 11 root ready for the no-root engine. usage: rootless/prepare.sh ROOT [lite]
# lite: without the parts of a phone that a guest does not need, and tuned for little memory
# Takes the guest's own programs from where rootless/build.sh put them.
set -euo pipefail
R=${1:?usage: prepare.sh ROOT [lite]}; LITE=${2:-}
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
# What a phone does not show to apps, and some of the guest's programs do not go on without; see path_call in engine.c
mkdir -p "$R"/sys/fs/fuse/connections "$R"/sys/class/{net,udc} "$R"/proc/net "$R"/proc/sys/net/ipv{4,6}/{conf/all,neigh}
printf 'nodev\ttmpfs\nnodev\tproc\nnodev\tsysfs\n\text4\n' > "$R/proc/filesystems"
echo 0 | tee "$R"/proc/sys/net/ipv4/ip_forward "$R"/proc/sys/net/ipv{4,6}/conf/all/forwarding > /dev/null
echo "0.50 0.50 0.50 1/500 1000" > "$R/proc/loadavg"
printf 'cpu  100 0 100 10000 0 0 0 0 0 0\ncpu0 100 0 100 10000 0 0 0 0 0 0\nintr 0\nctxt 0\nbtime 1600000000\nprocesses 1000\nprocs_running 1\nprocs_blocked 0\n' > "$R/proc/stat"
echo "Linux version 4.19.0 (droidbox)" > "$R/proc/version"
: | tee "$R"/proc/{vmstat,zoneinfo,diskstats,swaps,modules,interrupts} "$R"/proc/net/if_inet6 > /dev/null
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
# The storage that apps share, without FUSE; see SHARED in engine.c
sed -i -E '/^ *mount none (\/mnt\/user\/0|\/mnt\/runtime\/default|none) \/storage /d; s/^( *setprop persist\.sys\.fuse) true$/\1 false/; /^ *start console$/d' "$rc/init.rc"
mkdir -p "$R/storage/emulated" "$R/storage/self"; ln -sfn /storage/emulated/0 "$R/storage/self/primary"
for f in persist.sys.fuse persist.sys.fflag.override.settings_fuse; do
    sed -i "/^$f=/d" "$R/system/build.prop"; echo "$f=false" >> "$R/system/build.prop"
done
# Sound at full volume, since the phone has a volume of its own
sed -i '/^ro\.config\.media_vol_default=/d' "$R/system/build.prop"; echo ro.config.media_vol_default=15 >> "$R/system/build.prop"
# The engine provides these; programs look whether they are there before they open them
mkdir -p "$R/dev/binderfs"
for b in binder hwbinder vndbinder; do : > "$R/dev/binderfs/$b"; ln -sfn "/dev/binderfs/$b" "$R/dev/$b"; done
: > "$R/dev/ion" # shared memory for codecs, by the engine
sed -i '/setprop debug.stagefright.ccodec 0/d' "$R/vendor/etc/init/redroid.common.rc" # the older codecs are 32-bit only
sed -i "/bin\/ipconfigstore/d" "$R/vendor/etc/init/redroid.common.rc" # sets up a network card that is not there, and crashes
# init would show the linker's settings through a bind mount, which there is none of: write them where they are looked for
rm -rf "$R"/linkerconfig/*
sed -i -E 's#(linkerconfig --target) /linkerconfig/bootstrap$#\1 /linkerconfig#; s#^( *chmod 644) /linkerconfig/bootstrap/#\1 /linkerconfig/#; s#^( *copy) /linkerconfig/bootstrap/#\1 /linkerconfig/#; /mount none .*linkerconfig/d' "$rc/init.rc"
own=${DBX_WORK:-$HOME/droidbox-work}/rootless/${abi/arm64-v8a/arm64}
small() { [ "$(od -An -tu1 -j4 -N1 "$1" | tr -d ' ')" = 1 ]; } # a 32-bit program
cp "$own/audio_service" "$R/vendor/bin/hw/android.hardware.audio.service"
f="$R/vendor/bin/hw/android.hardware.media.omx@1.0-service"; ! small "$f" || cp "$own/omx_service" "$f"
# Where the media server is a 32-bit program: one that says no, since Android waits for it
f="$R/system/bin/mediaserver"; ! small "$f" || cp "$own/no_media" "$f"
f="$R/system/bin/cameraserver"; sed -i '/^config\.disable_cameraservice=/d' "$R/system/build.prop"
! small "$f" || echo config.disable_cameraservice=true >> "$R/system/build.prop"
# Services that cannot work here are not started: 32-bit ones, and those for hardware, kernel events and the phone network
off=" ueventd wificond vendor.wifi_hal_legacy vendor.ril-daemon vendor.sensors-hal-2-1-mock traced traced_probes traced_perf heapprofd usbd
 vendor.bluetooth-1-1 vendor.gnss-2-1 vendor.power.stats-hal-1-0-mock iorapd mdnsd incidentd storaged "
[ -z "$LITE" ] || off+="statsd mediametrics gpu credstore "
all_off=
for f in "$R"/system/etc/init/*.rc "$rc"/*.rc "$R"/vendor/etc/init/*.rc "$R"/vendor/etc/init/hw/*.rc "$R"/system/apex/*/etc/*.rc; do
    [ -f "$f" ] || continue
    names=
    while read -r _ name program _; do
        p=$R${program/#\/apex/\/system\/apex}
        class=$([ -f "$p" ] && od -An -tu1 -j4 -N1 "$p" | tr -d ' ' || echo 0)
        if [ "$class" = 1 ] || [[ "$off" =~ [[:space:]]"$name"[[:space:]] ]]; then names+=" $name "; fi
    done < <(grep -E '^service ' "$f")
    [ -n "$names" ] || grep -q '# by droidbox$' "$f" || continue
    all_off+=$names
    awk -v names="$names" '{ print } $1 == "service" && index(names, " " $2 " ") { print "    disabled # by droidbox" }' \
        <(grep -v '# by droidbox$' "$f") > "$f.new"
    cat "$f.new" > "$f"; rm "$f.new"
done
for n in $all_off; do sed -i -E "/^ *onrestart restart $n\$/d" "$rc"/*.rc; done # it would start them
# Others wait for what is declared here and does not come
rm -f "$R"/vendor/etc/vintf/manifest/android.hardware.{sensors,gnss,wifi,power.stats}@*.xml
python3 -I - "$R" <<'PY'
# What the vendor manifest declares, but has no 64-bit program or is off, would be waited for as well
import re, sys
root = sys.argv[1]; path = root + "/vendor/etc/vintf/manifest.xml"; text = open(path).read()
gone = ["android.hardware.bluetooth"]
omx = open(root + "/vendor/bin/hw/android.hardware.media.omx@1.0-service", "rb").read(5)
if omx[4] == 1: gone.append("android.hardware.media.omx")
text = re.sub(r" *<hal .*?</hal>\n", lambda m: "" if re.search("<name>(.*?)</name>", m[0])[1] in gone else m[0], text, flags=re.S)
open(path, "w").write(text)
PY
# netd talks to these through a pipe and gives up without an answer; the phone has its own firewall
for t in iptables-restore ip6tables-restore; do
    rm -f "$R/system/bin/$t"
    printf "%s\n" "#!/system/bin/sh" 'while read -r l; do case $l in "#PING") echo "$l" ;; esac; done' > "$R/system/bin/$t"
    chmod 755 "$R/system/bin/$t"
done
# What only 32-bit programs use, and drivers for graphics cards that nobody can reach from here
rm -rf "$R"/{system,vendor,system/apex/*}/lib "$R"/system/framework/{,oat/}{x86,arm} "$R"/system/apex/*/javalib/{x86,arm} "$R"/system/bin/arm \
    "$R"/vendor/lib64/hw/vulkan.{broadcom,freedreno,intel,intel_hasvk,nouveau,radeon,panfrost}.so
find "$R/system" -type d \( -path '*/oat/x86' -o -path '*/oat/arm' \) -prune -exec rm -rf {} +
# The one that installd calls to compile apps
[ ! -f "$R/system/apex/com.android.art/bin/dex2oat64" ] || for d in "" d; do ln -sf dex2oat${d}64 "$R/system/apex/com.android.art/bin/dex2oat${d}32"; done
# The screen, sound and input of the window on the host
L=${DBX_WORK:-$HOME/droidbox-work}/out/${abi/arm64-v8a/arm64}/vendor
cp "$L"/lib64/hw/{gralloc,hwcomposer,audio.primary}.droidbox.so "$R/vendor/lib64/hw/"
# Drawing on the phone's GPU: OpenGL by ANGLE and Vulkan by Mesa's Venus, which talks to the renderer beside the guest
A=${DBX_WORK:-$HOME/droidbox-work}/rootfs$([ $abi = x86_64 ] || echo -arm64)/system/lib64
cp "$A"/lib{EGL,GLESv1_CM,GLESv2}_angle.so "$R/vendor/lib64/egl/"
cp "$L/lib64/hw/vulkan.virtio.so" "$R/vendor/lib64/hw/"; cp "$A/libdrm.so" "$R/vendor/lib64/"
rm -f "$R"/vendor/lib64/egl/lib*_mesa.so "$R"/vendor/lib64/hw/vulkan.lvp.so "$R"/vendor/lib64/hw/gralloc.{cros,gbm,redroid,default}.so
cat > "$R/vendor/bin/gpu_config.sh" <<'SH'
#!/system/bin/sh
# Called by redroid's init script before SurfaceFlinger starts
if [ "$(getprop ro.boot.redroid_gpu_mode)" = host ]; then
    setprop ro.hardware.egl angle
    setprop ro.hardware.vulkan virtio
    # libvulkan waits for this property, which SurfaceFlinger sets only once it can draw: it would wait for itself
    setprop service.sf.present_timestamp 0
else
    setprop ro.hardware.egl swiftshader
    setprop ro.hardware.vulkan pastel
fi
SH
mkdir -p "$R/vendor/framework" "$R/dev/droidbox"; cp "$L/framework/droidbox-agent.jar" "$R/vendor/framework/"
# A part of the system server, which shows the host's network to Android; see rootless/guest/services
S=${DBX_WORK:-$HOME/droidbox-work}/rootless/services
cp "$S/droidbox-services.jar" "$R/system/framework/"
for n in android settings; do mkdir -p "$R/system/product/overlay/droidbox-$n"; cp "$S/droidbox-$n-overlay.apk" "$R/system/product/overlay/droidbox-$n/"; done
# adb at port 5566 of the host itself; see socket_call in engine.c
# Its own version, by which Android notices an update and gives new built-in apps their permissions
sed -i "s/^ro\.build\.version\.incremental=.*/ro.build.version.incremental=droidbox.$(date -u +%Y%m%d.%H%M%S)/" "$R/system/build.prop"
sed -i '/^service\.adb\.tcp\.port=/d' "$R/system/build.prop"; echo service.adb.tcp.port=5566 >> "$R/system/build.prop"
sed -i -E '/SYSTEMSERVERCLASSPATH/{s#:/system/framework/droidbox-services.jar##; s#$#:/system/framework/droidbox-services.jar#}' "$R/init.environ.rc"
sed -i -E '/^ro\.hardware\.(gralloc|hwcomposer|audio\.primary)=/d' "$R/vendor/build.prop"
printf 'ro.hardware.%s=droidbox\n' gralloc hwcomposer audio.primary >> "$R/vendor/build.prop"
cat > "$R/system/etc/init/droidbox.rc" <<'RC'
service droidbox-agent /system/bin/app_process -Djava.class.path=/vendor/framework/droidbox-agent.jar /system/bin --nice-name=droidbox-agent com.droidbox.agent.Main
    class late_start
    user system
    group system input
    disabled

on property:sys.boot_completed=1
    start droidbox-agent

# Without a battery Android would be an unplugged phone at 0 %. The level goes first: Android shuts down at 0.
service droidbox-setup /system/bin/sh /system/bin/droidbox-setup
    class late_start
    user root
    group root
    oneshot
    disabled

on property:sys.boot_completed=1
    start droidbox-setup
RC
cat > "$R/system/bin/droidbox-setup" <<'SH'
#!/system/bin/sh
cmd battery set -f level 100; cmd battery set -f ac 1; cmd battery set -f status 5; cmd battery set -f present 1
SH
chmod 644 "$R/system/etc/init/droidbox.rc"; chmod 755 "$R/system/bin/droidbox-setup"
[ -n "$LITE" ] || exit 0

# --- lite ---
# Apps for the phone network, Bluetooth, NFC, printing, backup, calendars and set-up by a company
for a in Bluetooth BluetoothMidiService NfcNci SecureElement PrintSpooler BuiltInPrintService PrintRecommendationService LocalTransport \
    SharedStorageBackup BackupRestoreConfirmation WallpaperBackup ManagedProvisioning DynamicSystemInstallationService Traceur EasterEgg CtsShimPrebuilt \
    CtsShimPrivPrebuilt CompanionDeviceManager MmsService SimAppDialog TeleService QuickSearchBox CalendarProvider Calendar BookmarkProvider MtpService \
    MusicFX PhotoTable BasicDreams LiveWallpapersPicker StatementService; do
    rm -rf "$R"/system/{app,priv-app,product/app,product/priv-app,system_ext/app,system_ext/priv-app}/$a
done
# Settings asks for printing without a look whether there is any
# System UI of this version does not start without the Wi-Fi feature, which costs nothing: there is no Wi-Fi service behind it
sed -i -E '/"android\.(hardware\.(bluetooth|nfc|telephony|location|sensor)|software\.(backup|managed_users|companion_device_setup))/d' "$R"/vendor/etc/permissions/*.xml
sed -i -E '/^(ro\.config\.low_ram|ro\.radio\.noril|dalvik\.vm\.heap(startsize|targetutilization|minfree|maxfree))=/d' "$R/vendor/build.prop" "$R/system/build.prop"
cat >> "$R/vendor/build.prop" <<'P'
ro.config.low_ram=true
ro.radio.noril=yes
dalvik.vm.heapstartsize=8m
dalvik.vm.heaptargetutilization=0.75
dalvik.vm.heapminfree=512k
dalvik.vm.heapmaxfree=8m
persist.traced.enable=0
media.metrics.enabled=0
P
# Fewer idle apps stay in memory
echo "settings put global activity_manager_constants max_cached_processes=4" >> "$R/system/bin/droidbox-setup"
