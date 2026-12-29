#!/bin/bash
# Builds what draws for the no-root app on the phone's side: virglrenderer's Vulkan part and droidbox-gpu.
# Needs the sources of build_virgl.sh, and libyuv from build_apk.sh. DBX_ARCH picks the phone's processor.
set -euo pipefail
. "$(dirname "$0")/env.sh"
export PATH=$DBX_WORK/venv/bin:$PATH
SRC=$DBX_WORK/src/virglrenderer; B=$SRC/build-android-$DBX_ARCH; O=$DBX_WORK/android/$DBX_ARCH/gpu
NDK=${ANDROID_NDK:-$DBX_WORK/sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64/bin
cpu=${DBX_ARCH/arm64/aarch64}; mkdir -p "$O"
cat > "$O/cross.ini" <<I
[binaries]
c = ['$NDK/clang', '--target=$cpu-linux-android30']
cpp = ['$NDK/clang++', '--target=$cpu-linux-android30']
ar = '$NDK/llvm-ar'
strip = '$NDK/llvm-strip'
pkg-config = ['env', 'PKG_CONFIG_LIBDIR=/nonexistent', '/usr/bin/pkg-config']
[built-in options]
c_args = ['-I$DBX_REPO/host', '-I$DBX_REPO/guest/include']
c_link_args = ['-Wl,-z,max-page-size=16384', '-landroid', '-lnativewindow']
[properties]
needs_exe_wrapper = true
[host_machine]
system = 'android'
cpu_family = '$cpu'
cpu = '$cpu'
endian = 'little'
I
[ -f "$B/build.ninja" ] || meson setup "$B" "$SRC" --cross-file "$O/cross.ini" -Dvenus=true -Dvrend=false -Dplatforms= \
    -Drender-server-mode=thread -Dbuildtype=release -Ddefault_library=static >/dev/null
ninja -C "$B" -j "$JOBS"
"$NDK/llvm-strip" -o "$O/venus" "$B/vtest/virgl_test_server"
"$NDK/clang" --target="$cpu-linux-android30" -std=gnu11 -O2 -s -Wall -Wextra -Werror -Wno-missing-field-initializers -I"$DBX_REPO/guest/include" -I"$DBX_REPO/host" \
    -I"$DBX_WORK/src/libyuv/include" -Wl,-z,max-page-size=16384 "$DBX_REPO/host/droidbox-gpu.c" "$DBX_WORK/android/$DBX_ARCH/libyuv/libyuv.a" \
    -lvulkan -lnativewindow -landroid -llog -lm -o "$O/droidbox-gpu"
ls -la "$O"
