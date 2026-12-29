#!/bin/bash
# Puts droidbox's modules on top of the Android 16 base image.
set -euo pipefail
. "$(dirname "$0")/env.sh"
CTX=$OUT/image
rm -rf "$CTX"; mkdir -p "$CTX/vendor"
cp -r "$DBX_REPO/image/vendor/." "$CTX/vendor/"
cp -r "$OUT/vendor/." "$CTX/vendor/"
if [ ! -d "$OUT/patched/system" ] || [ "$DBX_REPO/scripts/patch_memfd.py" -nt "$OUT/patched/system" ]; then
    sudo rm -rf "$OUT/patched"
    sudo python3 -I "$DBX_REPO/scripts/patch_memfd.py" "$ROOTFS" "$OUT/patched"
fi
cp -r "$OUT/patched/vendor/." "$CTX/vendor/"
cp -r "$OUT/patched/system" "$CTX/system"
# vold and servicemanager with their helpers (guest/vold, guest/servicemanager)
mkdir -p "$CTX/system/etc/init" "$CTX/system/lib64"
mv "$CTX"/vendor/lib64/libdroidbox_{vold,servicemanager}.so "$CTX/system/lib64/"
rm "$CTX"/vendor/lib64/libdroidbox_{netd,inet}.so # only on Android hosts; see android_root.py
sed '/^service vold /,/^    class core/ s|^    class core|&\n    setenv LD_PRELOAD libdroidbox_vold.so|' \
    "$ROOTFS/system/etc/init/vold.rc" > "$CTX/system/etc/init/vold.rc"
sed '/^service servicemanager /a\    setenv LD_PRELOAD libdroidbox_servicemanager.so' \
    "$ROOTFS/system/etc/init/servicemanager.rc" > "$CTX/system/etc/init/servicemanager.rc"
for s in vold servicemanager; do grep -q LD_PRELOAD "$CTX/system/etc/init/$s.rc"; done
python3 -I "$DBX_REPO/scripts/media_profiles.py" "$CTX/vendor/etc"
find "$CTX/vendor" "$CTX/system" -type d -exec chmod 755 {} +
find "$CTX/vendor" "$CTX/system" -type f -exec chmod 644 {} +
chmod 755 "$CTX"/vendor/bin/*
cat > "$CTX/Dockerfile" <<D
FROM --platform=$PLATFORM $BASE_IMAGE
COPY --chown=0:0 system /system
COPY --chown=0:0 vendor /vendor
D
docker build -q --platform "$PLATFORM" -t "$DBX_IMAGE:dev" "$CTX"
