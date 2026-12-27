#!/bin/bash
# Puts droidbox's modules on top of the Android 16 base image.
set -euo pipefail
. "$(dirname "$0")/env.sh"
CTX=$OUT/image
rm -rf "$CTX"; mkdir -p "$CTX/vendor"
cp -r "$DBX_REPO/image/vendor/." "$CTX/vendor/"
cp -r "$OUT/vendor/." "$CTX/vendor/"
[ -d "$OUT/patched/system" ] || sudo python3 -I "$DBX_REPO/scripts/patch_memfd.py" "$DBX_WORK/rootfs" "$OUT/patched"
cp -r "$OUT/patched/vendor/." "$CTX/vendor/"
cp -r "$OUT/patched/system" "$CTX/system"
python3 -I "$DBX_REPO/scripts/media_profiles.py" "$CTX/vendor/etc"
find "$CTX/vendor" "$CTX/system" -type d -exec chmod 755 {} +
find "$CTX/vendor" "$CTX/system" -type f -exec chmod 644 {} +
chmod 755 "$CTX"/vendor/bin/*
cat > "$CTX/Dockerfile" <<'D'
FROM redroid/redroid:16.0.0_64only-latest
COPY --chown=0:0 system /system
COPY --chown=0:0 vendor /vendor
D
docker build -q -t droidbox:dev "$CTX"
