#!/bin/bash
# Downloads everything the build needs, at fixed versions, into the work directory. What is there already is kept.
set -euo pipefail
. "$(dirname "$0")/env.sh"
mkdir -p "$AOSP" "$DBX_WORK/src"

# repo DIRECTORY URL REF COMMIT [SPARSE PATHS...]
repo() {
    local dir=$1 url=$2 ref=$3 commit=$4; shift 4
    if [ ! -d "$dir/.git" ]; then
        git init -q "$dir"; git -C "$dir" remote add origin "$url"
        [ $# = 0 ] || git -C "$dir" sparse-checkout set "$@"
        git -C "$dir" -c protocol.version=2 fetch -q --depth 1 ${1:+--filter=blob:none} origin "$ref"
        git -C "$dir" -c advice.detachedHead=false checkout -q FETCH_HEAD
    fi
    [ "$(git -C "$dir" rev-parse HEAD)" = "$commit" ] || { echo "$dir is not at $commit" >&2; exit 1; }
}
G=https://android.googlesource.com/platform; T=refs/tags
repo "$AOSP/bionic" $G/bionic $T/android-security-16.0.0_r7 09a271af557444c9a6b3f3146d6d474156fd6cdb &
repo "$AOSP/frameworks_native" $G/frameworks/native $T/android-vts-16.0_r1 2827a4a16b0340ecd07c2d5a6c89991799b362bb &
repo "$AOSP/hardware_interfaces" $G/hardware/interfaces $T/android-vts-16.0_r1 5688f7eb1e117ed26e642a695de300b7683acb87 &
repo "$AOSP/hardware_libhardware" $G/hardware/libhardware $T/android-security-16.0.0_r11 cd2b68d71a1dd9a45668ddd9a507000ccd7ff114 &
repo "$AOSP/system_core" $G/system/core $T/android-security-16.0.0_r11 68be0c2c0006a0740d0b1809abe4717308f90d15 &
repo "$AOSP/system_logging" $G/system/logging $T/android-security-16.0.0_r11 d78b713380007d3c0dde14712cbcbec27f491ad9 &
repo "$AOSP/system_media" $G/system/media $T/android-security-16.0.0_r7 f01e84b958fb6a887dc0e74e4b5ebd159f03860a &
patched() { # NAME, then as repo
    local name=$1 dir=$DBX_WORK/src/$1; shift
    [ -d "$dir/.git" ] && return
    repo "$dir" "$@"
    git -C "$dir" apply --whitespace=nowarn "$DBX_REPO/patches/$name.patch"
}
patched mesa https://gitlab.freedesktop.org/mesa/mesa.git $T/mesa-26.3.3 fdf425f62482414d8de33b623f2519819b5cb6a0 &
patched virglrenderer https://gitlab.freedesktop.org/virgl/virglrenderer.git \
    0ac77b273e0ae134a215a870962a7685865c49c3 0ac77b273e0ae134a215a870962a7685865c49c3 &
repo "$DBX_WORK/src/libyuv" https://chromium.googlesource.com/libyuv/libyuv \
    3cd1e08fbb06dba5658f0d69a56eddbaddcbf627 3cd1e08fbb06dba5658f0d69a56eddbaddcbf627 &
repo "$DBX_WORK/src/libjpeg-turbo" https://github.com/libjpeg-turbo/libjpeg-turbo.git \
    $T/3.1.2 4e151a4ad91001b3aa8c2ece2205c15f487ce320 &
fail=0; for j in $(jobs -p); do wait "$j" || fail=1; done
[ $fail = 0 ] || { echo "a download failed" >&2; exit 1; }

[ -x "$DBX_WORK/venv/bin/meson" ] || {
    python3 -m venv "$DBX_WORK/venv"
    "$DBX_WORK/venv/bin/pip" install -q meson==1.13.1 ninja==1.13.2 Mako==1.4.3 PyYAML==6.0.5 packaging==26.4
}
# Google's resource compiler; Ubuntu's is too old for the resources of Android 16
[ -x "$DBX_WORK/tools/aapt2" ] || {
    v=9.5.3-16666295; mkdir -p "$DBX_WORK/tools"; f=$DBX_WORK/tools/aapt2.jar
    curl -sSfL -o "$f" "https://dl.google.com/dl/android/maven2/com/android/tools/build/aapt2/$v/aapt2-$v-linux.jar"
    echo "fa1014cb1431622d292ef55ba870e75882ea19987bec541698b912f446a2d08f  $f" | sha256sum -c --quiet
    unzip -q -o "$f" aapt2 -d "$DBX_WORK/tools"; chmod 755 "$DBX_WORK/tools/aapt2"; rm "$f"
}
if [ ! -d "$ROOTFS/system" ]; then
    c=$(docker create --platform "$PLATFORM" "$BASE_IMAGE"); mkdir -p "$ROOTFS"
    docker export "$c" | sudo tar x -C "$ROOTFS"
    docker rm "$c" >/dev/null
fi
if [ -n "$CROSS" ] && [ ! -d "$SYSROOT/usr/include/SDL2" ]; then
    d=$DBX_WORK/debs$suffix
    # Only downloads and unpacks; none of the packages' programs run.
    sudo debootstrap --foreign --variant=minbase --arch="$DBX_ARCH" --components=main,universe \
        --include=libc6-dev,libgcc-11-dev,libsdl2-dev,libpulse-dev,libvulkan-dev,libturbojpeg0-dev,libyuv-dev,libepoxy-dev,libgbm-dev,libdrm-dev,libegl-dev \
        jammy "$d" http://ports.ubuntu.com/ubuntu-ports
    mkdir -p "$SYSROOT"
    for p in "$d"/var/cache/apt/archives/*.deb; do dpkg -x "$p" "$SYSROOT"; done
fi
echo "sources are in $DBX_WORK"
