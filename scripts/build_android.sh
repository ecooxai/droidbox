#!/bin/bash
# Builds the programs that run on an Android phone as host, with the NDK.
set -euo pipefail
. "$(dirname "$0")/env.sh"
NDK=${ANDROID_NDK:-$DBX_WORK/sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64/bin
pids=()
for arch in ${DBX_ARCHS:-x86_64 arm64}; do
    o=$DBX_WORK/android/$arch; mkdir -p "$o"
    "$NDK/clang" --target="${arch/arm64/aarch64}-linux-android24" -static -s -std=gnu11 -O2 -Wall -Wextra -Werror \
        "$DBX_REPO/android/native/enter.c" -o "$o/droidbox-enter" & pids+=($!)
done
for p in "${pids[@]}"; do wait "$p"; done
echo "built droidbox-enter"

# The guest's root, from the image that scripts/build_image.sh or build_release.sh made
image=$DBX_IMAGE:${DBX_TAG:-dev}
o=$DBX_WORK/android/$DBX_ARCH
"$DBX_REPO/scripts/build_guest.sh" >/dev/null
c=$(docker create "$image" x); trap 'docker rm "$c" >/dev/null' EXIT
docker export "$c" | python3 "$DBX_REPO/scripts/android_root.py" "$OUT/vendor/lib64/libdroidbox_netd.so" > "$o/root.tar.new"
mv "$o/root.tar.new" "$o/root.tar"
echo "built root.tar from $image"
