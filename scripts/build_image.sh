#!/bin/bash
# Puts droidbox's modules on top of the Android 16 base image.
set -euo pipefail
. "$(dirname "$0")/env.sh"
CTX=$OUT/image
rm -rf "$CTX"; mkdir -p "$CTX/vendor"
cp -r "$DBX_REPO/image/vendor/." "$CTX/vendor/"
cp -r "$OUT/vendor/." "$CTX/vendor/"
[ -d "$OUT/patched/system" ] || sudo python3 -I "$DBX_REPO/scripts/patch_memfd.py" "$ROOTFS" "$OUT/patched"
cp -r "$OUT/patched/vendor/." "$CTX/vendor/"
cp -r "$OUT/patched/system" "$CTX/system"
# vold with its helper (guest/vold)
mkdir -p "$CTX/system/etc/init" "$CTX/system/lib64"
mv "$CTX/vendor/lib64/libdroidbox_vold.so" "$CTX/system/lib64/"
sed '/^service vold /,/^    class core/ s|^    class core|&\n    setenv LD_PRELOAD libdroidbox_vold.so|' \
    "$ROOTFS/system/etc/init/vold.rc" > "$CTX/system/etc/init/vold.rc"
grep -q LD_PRELOAD "$CTX/system/etc/init/vold.rc"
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
