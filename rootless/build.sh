#!/bin/bash
# Builds the no-root engine. usage: rootless/build.sh [x86_64|arm64]...
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
NDK=${ANDROID_NDK:-$DBX_WORK/sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64/bin
for a in "${@:-$DBX_ARCH}"; do
    o=$DBX_WORK/rootless/$a; mkdir -p "$o"
    atomics=; [ "$a" = arm64 ] && atomics=-mno-outline-atomics
    "$NDK/clang" $atomics --target="${a/arm64/aarch64}-linux-android24" -std=gnu11 -O2 -g -Wall -Wextra -Werror -Wno-gnu-zero-variadic-macro-arguments \
        -ffreestanding -fno-builtin -fno-stack-protector -mno-implicit-float -fno-pic -fno-pie -mcmodel=large -static -nostdlib -Wl,--image-base=0x1000000000 \
        -Wl,-z,max-page-size=16384 "$DBX_REPO/rootless/engine.c" -o "$o/engine"
    for p in audio_service omx_service no_media; do
        "$NDK/clang" --target="${a/arm64/aarch64}-linux-android30" -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-parentheses \
            "$DBX_REPO/rootless/guest/$p.c" $([ $p != no_media ] || echo -lbinder_ndk) -o "$o/$p"
    done
    [ "$a" != arm64 ] || "$NDK/clang" --target=aarch64-linux-android30 -std=gnu11 -O2 -s -Wall -Wextra -Werror -shared -fPIC -Wl,-z,undefs \
        -Wl,-soname,libdroidbox_media.so "$DBX_REPO/rootless/guest/media_fit.c" -ldl -o "$o/libdroidbox_media.so"
    hal=("$NDK/clang" --target="${a/arm64/aarch64}-linux-android30" -std=gnu11 -O2 -fPIC -fvisibility=hidden -I"$DBX_REPO/guest/include")
    for i in hardware_libhardware/include_all system_core/lib{cutils,system}/include system_logging/liblog/include system_media/{,private/}camera/include; do hal+=(-isystem "$AOSP/$i"); done
    "${hal[@]}" -w -c "$AOSP/system_media/camera/src/camera_metadata.c" -o "$o/camera_metadata.o"
    "${hal[@]}" -s -Wall -Wextra -Werror -shared -Wl,-z,defs -Wl,-soname,camera.droidbox.so "$DBX_REPO"/{rootless/guest/camera/hal3.c,guest/camera/characteristics.c} \
        "$o/camera_metadata.o" -llog -ldl -o "$o/camera.droidbox.so"
    echo "built $o/engine and services"
done
# The part in Android's system server, compiled against stubs of what the SDK does not show
SDK=${ANDROID_HOME:-$DBX_WORK/sdk}; T=$SDK/build-tools/36.0.0; JAR=$SDK/platforms/android-36/android.jar
S=$DBX_REPO/rootless/guest/services; o=$DBX_WORK/rootless/services
rm -rf "$o"; mkdir -p "$o"/{stubs,classes}
javac -Xlint:-options --release 11 -cp "$JAR" -d "$o/stubs" $(find "$S/stubs" -name '*.java')
javac -Xlint:-options --release 11 -cp "$o/stubs:$JAR" -d "$o/classes" $(find "$S/src" -name '*.java')
"$T/d8" --release --min-api 30 --classpath "$o/stubs" --lib "$JAR" --output "$o/droidbox-services.jar" $(find "$o/classes" -name '*.class')
KEY=${DBX_KEYSTORE:-$DBX_WORK/droidbox.keystore}
[ -f "$KEY" ] || keytool -genkeypair -keystore "$KEY" -storepass droidbox -alias droidbox -keyalg RSA -keysize 3072 -validity 20000 -dname CN=droidbox 2>/dev/null
for n in android settings; do
    "$T/aapt2" compile --dir "$S/overlay/$n/res" -o "$o/$n.zip"
    "$T/aapt2" link -I "$JAR" --no-resource-deduping --manifest "$S/overlay/$n/AndroidManifest.xml" --min-sdk-version 30 --target-sdk-version 30 -o "$o/base.apk" "$o/$n.zip"
    "$T/zipalign" -f 4 "$o/base.apk" "$o/aligned.apk"
    "$T/apksigner" sign --ks "$KEY" --ks-pass "pass:${DBX_KEYSTORE_PASS:-droidbox}" --out "$o/droidbox-$n-overlay.apk" "$o/aligned.apk"
done
echo "built $o/droidbox-services.jar, overlays"
