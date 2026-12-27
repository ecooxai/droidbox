#!/bin/bash
# Builds the host's Vulkan renderer: virglrenderer with droidbox's shared-image import.
set -euo pipefail
. "$(dirname "$0")/env.sh"
SRC=$DBX_WORK/src/virglrenderer
export PATH=$DBX_WORK/venv/bin:$PATH
if [ ! -d "$SRC" ]; then
    git clone -q --filter=blob:none https://gitlab.freedesktop.org/virgl/virglrenderer.git "$SRC"
    git -C "$SRC" checkout -q 0ac77b2
    git -C "$SRC" apply "$DBX_REPO/patches/virglrenderer.patch"
fi
[ -f "$SRC/build/build.ninja" ] || meson setup "$SRC/build" "$SRC" --prefix="$DBX_WORK/host" \
    -Dvenus=true -Dplatforms=egl -Dbuildtype=release
ninja -C "$SRC/build" -j "$JOBS" install
