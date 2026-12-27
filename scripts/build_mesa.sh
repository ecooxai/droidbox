#!/bin/bash
# Builds the guest's Vulkan driver: Mesa's Venus with droidbox's changes, against bionic.
set -euo pipefail
. "$(dirname "$0")/env.sh"
SRC=$DBX_WORK/src/mesa; B=$OUT/mesa
export PATH=$DBX_WORK/venv/bin:$PATH
case $DBX_ARCH in x86_64) ASM=asm-x86 ;; arm64) ASM=asm-arm64 ;; esac
CPU=${DBX_ARCH/arm64/aarch64}; TRIPLE=$CPU-linux-android34
BIONIC=$AOSP/bionic/libc
if [ ! -d "$SRC" ]; then
    git clone -q --depth 1 -b mesa-26.3.3 https://gitlab.freedesktop.org/mesa/mesa.git "$SRC"
    git -C "$SRC" apply "$DBX_REPO/patches/mesa.patch"
fi
[ -d "$OUT/stubs" ] || { echo "run build_guest.sh first" >&2; exit 1; }
# What the NDK's crtbegin_so.o provides to a shared library (atexit, __dso_handle).
clang-15 --target="$TRIPLE" -O2 -fPIC -nostdlibinc -I"$BIONIC" -isystem "$BIONIC/include" \
    -isystem "$BIONIC/kernel/uapi/$ASM" -isystem "$BIONIC/kernel/uapi" -isystem "$BIONIC/kernel/android/uapi" \
    -c "$BIONIC/arch-common/bionic/crtbegin_so.c" -o "$OUT/crtbegin_so.o"
cat > "$OUT/mesa-cross.ini" <<I
[constants]
common = ['--target=$TRIPLE', '-nostdlibinc', '-Wno-unused-command-line-argument', '-I$DBX_REPO/guest/include', '-isystem', '$BIONIC/include', '-isystem', '$BIONIC/kernel/uapi/$ASM', '-isystem', '$BIONIC/kernel/uapi', '-isystem', '$BIONIC/kernel/android/uapi']
link = ['--target=$TRIPLE', '-nostdlib', '-fuse-ld=lld-15', '-Wl,-z,max-page-size=16384', '-L$OUT/stubs', '$OUT/crtbegin_so.o', '-Wl,--no-as-needed', '-lc', '-lm', '-ldl', '-Wl,--as-needed']
[binaries]
c = 'clang-15'
cpp = 'clang++-15'
ar = 'llvm-ar-15'
strip = 'llvm-strip-15'
pkg-config = ['env', 'PKG_CONFIG_LIBDIR=/nonexistent', '/usr/bin/pkg-config']
[built-in options]
c_args = common
cpp_args = ['-nostdinc++', '-isystem', '/usr/lib/llvm-15/include/c++/v1'] + common + ['-fno-exceptions', '-D_LIBCPP_HAS_NO_VENDOR_AVAILABILITY_ANNOTATIONS']
c_link_args = link
cpp_link_args = link
[host_machine]
system = 'android'
cpu_family = '$CPU'
cpu = '$CPU'
endian = 'little'
[properties]
needs_exe_wrapper = true
I
[ -f "$B/build.ninja" ] || meson setup "$B" "$SRC" --cross-file "$OUT/mesa-cross.ini" \
    -Dplatforms=android -Dandroid-stub=true -Dandroid-libbacktrace=disabled -Dvulkan-drivers=virtio \
    -Dgallium-drivers= -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dopengl=false \
    -Dplatform-sdk-version=36 -Dallow-fallback-for=libdrm -Dbuildtype=release -Db_ndebug="${NDEBUG:-true}" \
    -Dzlib=disabled -Dzstd=disabled -Dexpat=disabled -Dxmlconfig=disabled -Dshader-cache=disabled
ninja -C "$B" -j "$JOBS" src/virtio/vulkan/libvulkan_virtio.so
mkdir -p "$OUT/vendor/lib64/hw"
llvm-strip-15 -o "$OUT/vendor/lib64/hw/vulkan.virtio.so" "$B/src/virtio/vulkan/libvulkan_virtio.so"
echo "built vendor/lib64/hw/vulkan.virtio.so"
