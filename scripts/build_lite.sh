#!/bin/bash
# The lite image: the release image without the parts of a phone that a guest does not need, and tuned for little memory.
# Needs build_release.sh's image. With --package, also a folder that runs from anywhere, like build_release.sh.
set -euo pipefail
. "$(dirname "$0")/env.sh"
CTX=${OUT:?}/lite-image; rm -rf "${OUT:?}/lite-image"; mkdir -p "$CTX"
cp -r "$DBX_REPO/image/lite/vendor" "$CTX/"
"$DBX_REPO/scripts/build_overlay.sh" >/dev/null
cp -r "$OUT/lite-vendor/." "$CTX/vendor/"
c=$(docker create --platform "$PLATFORM" "$DBX_IMAGE:release"); trap 'docker rm "$c" >/dev/null' EXIT
mkdir -p "$CTX/vendor/etc/permissions" "$CTX/vendor/etc/vintf"
for f in etc/permissions/handheld_core_hardware.xml etc/vintf/manifest.xml build.prop; do docker cp -q "$c:/vendor/$f" "$CTX/vendor/$f"; done
# The feature Bluetooth stays: without its service in the system, Settings > Accessibility crashes. It is off, and its programs are.
sed -i -E '/"android\.(software\.(backup|print|companion_device_setup|managed_users|telecom))"/d' \
    "$CTX/vendor/etc/permissions/handheld_core_hardware.xml"
python3 -I - "$CTX/vendor/etc/vintf/manifest.xml" <<'P'
import re, sys
s = open(sys.argv[1]).read()
new, n = re.subn(r"\s*<hal(?: [^>]*)?>\s*<name>android\.hardware\.bluetooth</name>.*?</hal>", "", s, flags=re.S)
if n != 1: sys.exit("manifest.xml: Bluetooth is not there")
open(sys.argv[1], "w").write(new)
P
# As on phones with little memory. The heaps grow in smaller steps.
sed -i -E '/^(ro\.config\.low_ram|dalvik\.vm\.heap(startsize|targetutilization|minfree|maxfree))=/d' "$CTX/vendor/build.prop"
cat >> "$CTX/vendor/build.prop" <<'P'
ro.config.low_ram=true
ro.radio.noril=yes
dalvik.vm.heapstartsize=8m
dalvik.vm.heaptargetutilization=0.75
dalvik.vm.heapminfree=512k
dalvik.vm.heapmaxfree=8m
P
find "$CTX/vendor" -type d -exec chmod 755 {} +; find "$CTX/vendor" -type f -exec chmod 644 {} +
docker export "$c" | python3 -I "$DBX_REPO/scripts/tar_without.py" "$DBX_REPO/image/lite.txt" |
    docker import --platform "$PLATFORM" -c 'ENTRYPOINT ["/init","qemu=1","androidboot.hardware=redroid"]' - "$DBX_IMAGE:release-lite-base" >/dev/null
printf 'FROM %s\nCOPY --chown=0:0 vendor /vendor\n' "$DBX_IMAGE:release-lite-base" > "$CTX/Dockerfile"
docker build -q --platform "$PLATFORM" -t "$DBX_IMAGE:release-lite" "$CTX"
if [ "${1:-}" = --package ]; then
    D=$OUT/droidbox-lite-linux-$DBX_ARCH; rm -rf "${OUT:?}/droidbox-lite-linux-$DBX_ARCH"; mkdir -p "$D"
    cp -r "$HOST/bin" "$HOST/libexec" "$HOST/lib" "$D/"
    sed 's/:release\([ ;)]\)/:release-lite\1/g' "$DBX_REPO/host/droidbox" > "$D/droidbox"; chmod 755 "$D/droidbox"
    docker save "$DBX_IMAGE:release-lite" | zstd -T0 -10 -q -o "$D/android.tar.zst"
    du -sh "$D"
fi
