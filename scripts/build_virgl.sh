#!/bin/bash
# Builds the host's Vulkan renderer: virglrenderer with droidbox's shared-image import.
set -euo pipefail
. "$(dirname "$0")/env.sh"
SRC=$DBX_WORK/src/virglrenderer
export PATH=$DBX_WORK/venv/bin:$PATH
[ -f "$SRC/build/build.ninja" ] || meson setup "$SRC/build" "$SRC" --prefix="$DBX_WORK/host" \
    -Dvenus=true -Dplatforms=egl -Dbuildtype=release
ninja -C "$SRC/build" -j "$JOBS" install
