#!/bin/bash
# redroid's media and DRM servers for arm64 are 32-bit programs, which the engine cannot run. This puts the 64-bit ones of
# Google's Android 11 image in their place. usage: rootless/media64.sh ROOT, before prepare.sh
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
R=${1:?usage: media64.sh ROOT}
. "$DBX_REPO/rootless/image30.sh"
take_programs bin/mediaserver bin/drmserver
# See guest/media_fit.c
cp "$DBX_WORK/rootless/arm64/libdroidbox_media.so" "$R/system/lib64/"
rc=$R/system/etc/init/mediaserver.rc
grep -q LD_PRELOAD "$rc" || sed -i '/^service media /a\    setenv LD_PRELOAD libdroidbox_media.so' "$rc"
