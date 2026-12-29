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
[ "${1:-}" = starter ] && exit

# The guest's root, from the image that scripts/build_image.sh or build_release.sh made
image=$DBX_IMAGE:${DBX_TAG:-dev}
n=root; case $image in *-lite) n=root-lite ;; esac
o=$DBX_WORK/android/$DBX_ARCH
"$DBX_REPO/scripts/build_guest.sh" >/dev/null
"$DBX_REPO/scripts/build_agent.sh" >/dev/null
"$DBX_REPO/scripts/build_overlay.sh" >/dev/null
c=$(docker create --platform "$PLATFORM" "$image" x); trap 'docker rm "$c" >/dev/null' EXIT
t=$(mktemp -d "$DBX_WORK/root.XXXXXX")
trap 'docker rm "$c" >/dev/null; sudo rm -rf "$t"' EXIT
docker export "$c" | python3 "$DBX_REPO/scripts/android_root.py" "$OUT/vendor/lib64" |
    sudo tar -x --xattrs --xattrs-include='*' --numeric-owner -C "$t"
sudo chown 0:0 "$t"; sudo chmod 755 "$t"
# The newest modules, in case the image is older
tar -c --mode=go-w --owner=0 --group=2000 -C "$DBX_REPO/image" vendor -C "$OUT" vendor/lib64 vendor/bin vendor/framework vendor/overlay | sudo tar -x -C "$t"
sudo mv "$t"/vendor/lib64/libdroidbox_{vold,servicemanager}.so "$t/system/lib64/"
sudo rm "$t"/vendor/lib64/libdroidbox_{netd,inet}.so
grep -q LD_PRELOAD "$t/system/etc/init/servicemanager.rc" || { echo "the image is too old: run build_image.sh" >&2; exit 1; }
sudo chmod 755 "$t"/vendor/bin/{gpu_config.sh,droidbox-camera}
# Compressed and read-only, as Android's own partitions are
sudo mkfs.erofs -zlz4 "$o/$n.img.new" "$t" >/dev/null
sudo chown "$(id -u):$(id -g)" "$o/$n.img.new"
mv "$o/$n.img.new" "$o/$n.img"
echo "built $n.img from $image, $(($(stat -c %s "$o/$n.img") >> 20)) MB"
