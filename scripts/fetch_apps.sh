#!/bin/bash
# Downloads the apps of the release image: Firefox Nightly and Material Files (open source, from F-Droid).
set -euo pipefail
. "$(dirname "$0")/env.sh"
D=$DBX_WORK/dl/apps$suffix; mkdir -p "$D"
get() { # NAME SHA256 URL
    [ -f "$D/$1.apk" ] && echo "$2  $D/$1.apk" | sha256sum -c --status && return
    curl -fL --retry 3 -o "$D/$1.part" "$3"
    echo "$2  $D/$1.part" | sha256sum -c --quiet && mv "$D/$1.part" "$D/$1.apk"
}
case $DBX_ARCH in
x86_64) abi=x86_64 sum=261f6be8550ada7e1939bf03720451c78a50eea3f89fe93de1a8dd028f85386f ;;
arm64) abi=arm64-v8a sum=b6de54b2d4050cb50bd2d914b48b0d26cac5151abab4a0d70a4472e091eaa659 ;;
esac
get FirefoxNightly $sum \
    https://archive.mozilla.org/pub/fenix/nightly/2026/12/2026-12-27-08-38-49-fenix-164.0a1-android-$abi/fenix-164.0a1.multi.android-$abi.apk
get MaterialFiles 2fe900bf43d725b655008d438f5ca46d0da0f301e3784403b5b96c3fc2df6e8a \
    https://f-droid.org/repo/me.zhanghai.android.files_40.apk
echo "apps in $D"
