#!/bin/bash
# Changed settings of Android's own apps: of the media provider, for a Download folder that the host also writes to,
# and of Settings, more of them in the lite version.
set -euo pipefail
. "$(dirname "$0")/env.sh"
O=$OUT/overlay; rm -rf "${OUT:?}/overlay" "$OUT/lite-vendor/overlay"; mkdir -p "$O"
T=$DBX_WORK/tools/aapt2 # scripts/fetch_sources.sh
KEY=${DBX_KEYSTORE:-$DBX_WORK/droidbox.keystore}
[ -f "$KEY" ] || keytool -genkeypair -keystore "$KEY" -storepass droidbox -alias droidbox -keyalg RSA -keysize 3072 \
    -validity 10000 -dname CN=droidbox 2>/dev/null
build() { # NAME FOLDER
    local a=$DBX_REPO/guest/overlay/$1; mkdir -p "$2"
    "$T" compile --dir "$a/res" -o "$O/$1.zip"
    "$T" link -I "$ROOTFS/system/framework/framework-res.apk" --manifest "$a/AndroidManifest.xml" \
        --min-sdk-version 36 --target-sdk-version 36 -o "$O/$1.apk" "$O/$1.zip"
    apksigner sign --min-sdk-version 30 --ks "$KEY" --ks-pass "pass:${DBX_KEYSTORE_PASS:-droidbox}" \
        --out "$2/droidbox-$1.apk" "$O/$1.apk"
    rm -f "$2/droidbox-$1.apk.idsig"
    echo "built droidbox-$1.apk"
}
build media "$OUT/vendor/overlay"
build settings "$OUT/vendor/overlay"
build lite "$OUT/lite-vendor/overlay"
build lite-off "$OUT/lite-vendor/overlay"
