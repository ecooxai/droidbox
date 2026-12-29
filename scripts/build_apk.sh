#!/bin/bash
# build_apk.sh: the app for Android phones, with the guest's root inside. Needs build_android.sh's results.
# DBX_ARCH picks the phone's processor; DBX_KEYSTORE a signing key (default: one of the work directory, made once).
set -euo pipefail
. "$(dirname "$0")/env.sh"
SDK=${ANDROID_HOME:-$DBX_WORK/sdk}; T=$SDK/build-tools/36.0.0; JAR=$SDK/platforms/android-36/android.jar
NDK=${ANDROID_NDK:-$SDK/ndk/28.2.13676358}
A=$DBX_REPO/android/app; W=$DBX_WORK/android/$DBX_ARCH; O=$W/apk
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
CC=("$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" --target="${DBX_ARCH/arm64/aarch64}-linux-android34" -std=gnu11 -O2 -fPIC
    -fvisibility=hidden -Wall -Wextra -Werror -I"$A/native" -I"$DBX_REPO/guest/include")
"${CC[@]}" -O3 -Dmain=camera_main -I"$DBX_WORK/src/libyuv/include" -I"$DBX_WORK/src/libjpeg-turbo/src" \
    -c "$DBX_REPO/host/droidbox-camera.c" -o "$O/camera.o"
"${CC[@]}" -shared -s -Wl,-z,defs -Wl,-z,max-page-size=16384 "$A/native/window.c" "$A/native/audio.c" "$O/camera.o" \
    "$W/libyuv/libyuv.a" "$W/libjpeg-turbo/libturbojpeg.a" -lc++_static -lc++abi \
    -landroid -lnativewindow -laaudio -lcamera2ndk -lmediandk -llog -lm -o "$O/root/lib/$ABI/libdroidbox.so"
cp "$W/droidbox-enter" "$O/root/lib/$ABI/libdroidbox-enter.so"

"$T/aapt2" compile --dir "$A/res" -o "$O/res.zip"
"$T/aapt2" link -I "$JAR" --manifest "$A/AndroidManifest.xml" --java "$O/gen" --version-name "$VERSION" \
    --version-code "$CODE" -o "$O/base.apk" "$O/res.zip"
javac -Xlint:-options --release 17 -cp "$JAR" -d "$O/classes" "$O"/gen/com/droidbox/app/R.java "$A"/src/com/droidbox/app/*.java
"$T/d8" --release --min-api 34 --lib "$JAR" --output "$O/root" $(find "$O/classes" -name '*.class')
mkdir "$O/root/assets"; ln "$W/${DBX_ROOT_IMAGE:-root.img}" "$O/root/assets/root.img"
(cd "$O/root" && zip -q -r ../base.apk classes.dex lib && zip -q -0 ../base.apk assets/root.img)
"$T/zipalign" -f -p 4 "$O/base.apk" "$O/aligned.apk"
KEY=${DBX_KEYSTORE:-$DBX_WORK/droidbox.keystore}
[ -f "$KEY" ] || keytool -genkeypair -keystore "$KEY" -storepass droidbox -alias droidbox -keyalg RSA -keysize 3072 \
    -validity 20000 -dname CN=droidbox 2>/dev/null
"$T/apksigner" sign --ks "$KEY" --ks-pass "pass:${DBX_KEYSTORE_PASS:-droidbox}" --v1-signing-enabled false \
    --v4-signing-enabled false --out "$W/droidbox-android-$DBX_ARCH.apk" "$O/aligned.apk"
rm -rf "$O/root/assets" "$O/base.apk" "$O/aligned.apk"
echo "built droidbox-android-$DBX_ARCH.apk, $(($(stat -c %s "$W/droidbox-android-$DBX_ARCH.apk") >> 20)) MB"
