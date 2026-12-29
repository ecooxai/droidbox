#!/bin/bash
# redroid's media and DRM servers for arm64 are 32-bit programs, which the engine cannot run. This puts the 64-bit ones of Google's
# Android 11 emulator image (the open-source one, "default") in their place, with the libraries that the root lacks.
# usage: rootless/media64.sh ROOT, before prepare.sh
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
R=${1:?usage: media64.sh ROOT}; D=$DBX_WORK/dl/g30/arm64; mkdir -p "$D"
SHA=cb50112cf2dd234a71e2a29b0241c23dbb37dd5fc3156c68cc9c49d0f58ad304
[ -f "$D/s.zip" ] || { curl -fL -o "$D/s.zip.new" https://dl.google.com/android/repository/sys-img/android/arm64-v8a-30_r02.zip; mv "$D/s.zip.new" "$D/s.zip"; }
[ -f "$D/.unpacked" ] || {
    echo "$SHA  $D/s.zip" | sha256sum -c --quiet
    unzip -qo "$D/s.zip" -d "$D"
    python3 -I "$DBX_REPO/rootless/tools/unsuper.py" "$D/arm64-v8a/system.img" "$D" > "$D/log"
    : > "$D/.unpacked"
}
take() { # FILE below /system
    debugfs -R "dump /system/$1 $R/system/$1.new" "$D/system.img" 2>/dev/null
    [ -s "$R/system/$1.new" ] || { rm -f "$R/system/$1.new"; echo "not in the image: $1" >&2; return 1; }
    rm -f "$R/system/$1"; mv "$R/system/$1.new" "$R/system/$1"; chmod "$2" "$R/system/$1"; echo "took $1"
}
have() { compgen -G "$R/system/lib64/$1" > /dev/null || compgen -G "$R/system/lib64/bootstrap/$1" > /dev/null || compgen -G "$R/system/apex/*/lib64/$1" > /dev/null || compgen -G "$R/system/apex/*/lib64/bionic/$1" > /dev/null; }
todo=(bin/mediaserver bin/drmserver)
for f in "${todo[@]}"; do take "$f" 755; done
while [ ${#todo[@]} -gt 0 ]; do
    f=${todo[0]}; todo=("${todo[@]:1}")
    for l in $(readelf -d "$R/system/$f" | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p'); do
        have "$l" || { take "lib64/$l" 644; todo+=("lib64/$l"); }
    done
done
# See guest/media_fit.c
cp "$DBX_WORK/rootless/arm64/libdroidbox_media.so" "$R/system/lib64/"
rc=$R/system/etc/init/mediaserver.rc
grep -q LD_PRELOAD "$rc" || sed -i '/^service media /a\    setenv LD_PRELOAD libdroidbox_media.so' "$rc"
