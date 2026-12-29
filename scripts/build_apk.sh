#!/bin/bash
# build_apk.sh [root [lite]]: the app for Android phones, with the guest's root inside. Needs build_android.sh's results.
# build_apk.sh noroot [lite]: the app that needs no root, with Android 11 from rootless/build_root.sh.
# DBX_DEV=1 leaves the no-root Android out, to update an installed app quickly, and lets run-as and debuggers in.
# DBX_ARCH picks the phone's processor; DBX_KEYSTORE a signing key (default: one of the work directory, made once).
set -euo pipefail
. "$(dirname "$0")/env.sh"
SDK=${ANDROID_HOME:-$DBX_WORK/sdk}; T=$SDK/build-tools/36.0.0; JAR=$SDK/platforms/android-36/android.jar
NDK=${ANDROID_NDK:-$SDK/ndk/28.2.13676358}
A=$DBX_REPO/android/app; W=$DBX_WORK/android/$DBX_ARCH
KIND=${1:-root}; NAME=droidbox${2:+-$2}-android-$DBX_ARCH; API=34; GUEST=$A/src/com/droidbox/app/Guest.java
if [ "$KIND" = noroot ]; then
    NAME=droidbox-noroot${2:+-$2}-android-$DBX_ARCH${DBX_DEV:+-dev}; API=30; GUEST=$DBX_REPO/rootless/app/src/com/droidbox/app/Guest.java
    ROOT=$DBX_WORK/rootless/$DBX_ARCH/root${2:+-$2}
    [ -d "$ROOT" ] || { echo "$ROOT is missing: rootless/build_root.sh $*" >&2; exit 1; }
fi
O=$W/$NAME
case $DBX_ARCH in x86_64) ABI=x86_64 ;; arm64) ABI=arm64-v8a ;; esac
VERSION=${DBX_VERSION:-$(git -C "$DBX_REPO" describe --tags --always 2>/dev/null)}
CODE=${DBX_VERSION_CODE:-$(git -C "$DBX_REPO" rev-list --count HEAD)}

# libyuv and libjpeg-turbo for the camera's pictures
library() { # NAME, cmake arguments...
    local name=$1 b=$W/$1; shift
    [ -f "$b/done" ] && return
    cmake -S "$DBX_WORK/src/$name" -B "$b" -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=$ABI -DANDROID_PLATFORM=android-34 -DCMAKE_BUILD_TYPE=Release "$@" >/dev/null
    cmake --build "$b" -j "$JOBS" --target "${TARGET:?}" >/dev/null && touch "$b/done"
}
TARGET=yuv library libyuv -DCMAKE_DISABLE_FIND_PACKAGE_JPEG=ON & a=$!
TARGET=turbojpeg-static library libjpeg-turbo -DENABLE_SHARED=OFF -DWITH_SIMD=$([ "$DBX_ARCH" = arm64 ] && echo ON || { command -v nasm >/dev/null && echo ON || echo OFF; }) & b=$!
wait $a; wait $b

rm -rf "$O"; mkdir -p "$O"/{gen,classes,root/lib/$ABI}
CC=("$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" --target="${DBX_ARCH/arm64/aarch64}-linux-android$API" -std=gnu11 -O2 -fPIC
    -fvisibility=hidden -Wall -Wextra -Werror -I"$A/native" -I"$DBX_REPO/guest/include")
"${CC[@]}" -O3 -Dmain=camera_main -I"$DBX_WORK/src/libyuv/include" -I"$DBX_WORK/src/libjpeg-turbo/src" \
    -c "$DBX_REPO/host/droidbox-camera.c" -o "$O/camera.o"
"${CC[@]}" -shared -s -Wl,-z,defs -Wl,-z,max-page-size=16384 "$A/native/window.c" "$A/native/audio.c" "$O/camera.o" \
    "$W/libyuv/libyuv.a" "$W/libjpeg-turbo/libturbojpeg.a" -lc++_static -lc++abi \
    -landroid -lnativewindow -laaudio -lcamera2ndk -lmediandk -llog -lm -o "$O/root/lib/$ABI/libdroidbox.so"
cp "$A/AndroidManifest.xml" "$O/AndroidManifest.xml"; rename=()
if [ "$KIND" = noroot ]; then
    cp "$DBX_WORK/rootless/$DBX_ARCH/engine" "$O/root/lib/$ABI/libdroidbox-engine.so"
    "$DBX_REPO/scripts/build_android_gpu.sh"
    cp "$W/gpu/venus" "$O/root/lib/$ABI/libdroidbox-venus.so"; cp "$W/gpu/droidbox-gpu" "$O/root/lib/$ABI/libdroidbox-gpu.so"
    # Apps for Android 9 may run programs from their own folder, open shared memory the old way and see the network
    sed -i 's/minSdkVersion="[0-9]*"/minSdkVersion="'$API'"/; s/targetSdkVersion="[0-9]*"/targetSdkVersion="28"/; s/android:label="droidbox"/android:label="droidbox 11"/
        s#^    <uses-permission android:name="android.permission.CAMERA" />#&\n    <uses-permission android:name="android.permission.INTERNET" />\n    <uses-permission android:name="android.permission.ACCESS_NETWORK_STATE" />\n    <uses-permission android:name="android.permission.READ_EXTERNAL_STORAGE" />\n    <uses-permission android:name="android.permission.WRITE_EXTERNAL_STORAGE" />#' "$O/AndroidManifest.xml"
    rename=(--rename-manifest-package com.droidbox.noroot)
    [ -z "${DBX_DEV:-}" ] || rename+=(--debug-mode)
else
    cp "$W/droidbox-enter" "$O/root/lib/$ABI/libdroidbox-enter.so"
fi

"$T/aapt2" compile --dir "$A/res" -o "$O/res.zip"
"$T/aapt2" link -I "$JAR" "${rename[@]}" --manifest "$O/AndroidManifest.xml" --java "$O/gen" --version-name "$VERSION" \
    --version-code "$CODE" -o "$O/base.apk" "$O/res.zip"
javac -Xlint:-options --release 17 -cp "$JAR" -d "$O/classes" "$O"/gen/com/droidbox/app/R.java "$GUEST" "$A"/src/com/droidbox/app/{MainActivity,GuestService,Native}.java
"$T/d8" --release --min-api $API --lib "$JAR" --output "$O/root" $(find "$O/classes" -name '*.class')
mkdir "$O/root/assets"
if [ "$KIND" = noroot ] && [ -n "${DBX_DEV:-}" ]; then
    echo dev > "$O/root/assets/dev"
elif [ "$KIND" = noroot ]; then
    (cd "$ROOT" && find . -mindepth 1 \( -type f -o -type d -o -type l \) \( -path './data/*' -o -path './dev/droidbox/*' -o -path './dev/socket/*' -o -path './dev/__properties__*' -o -path './dev/.*' \) -prune \
        -o \( -type f -o -type d -o -type l \) -printf '%P\0' | sort -z |
        tar -c --format=gnu --no-recursion --hard-dereference --owner=0 --group=0 --mtime=@0 --null -T -) | { command -v pigz >/dev/null && pigz -9 || gzip -6; } > "$O/root/assets/root.tgz"
    sha256sum < "$O/root/assets/root.tgz" | cut -c1-64 > "$O/root/assets/root.id"
else
    ln "$W/root${2:+-$2}.img" "$O/root/assets/root.img"
fi
(cd "$O/root" && zip -q -r ../base.apk classes.dex lib && zip -q -0 ../base.apk assets/*)
"$T/zipalign" -f -p 4 "$O/base.apk" "$O/aligned.apk"
KEY=${DBX_KEYSTORE:-$DBX_WORK/droidbox.keystore}
[ -f "$KEY" ] || keytool -genkeypair -keystore "$KEY" -storepass droidbox -alias droidbox -keyalg RSA -keysize 3072 \
    -validity 20000 -dname CN=droidbox 2>/dev/null
"$T/apksigner" sign --ks "$KEY" --ks-pass "pass:${DBX_KEYSTORE_PASS:-droidbox}" --v1-signing-enabled false \
    --v4-signing-enabled false --out "$W/$NAME.apk" "$O/aligned.apk"
rm -rf "$O/root/assets" "$O/base.apk" "$O/aligned.apk"
echo "built $NAME.apk, $(($(stat -c %s "$W/$NAME.apk") >> 20)) MB"
