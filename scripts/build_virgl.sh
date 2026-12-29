#!/bin/bash
# Builds the host's Vulkan renderer: virglrenderer with droidbox's shared-image import.
set -euo pipefail
. "$(dirname "$0")/env.sh"
SRC=$DBX_WORK/src/virglrenderer
export PATH=$DBX_WORK/venv/bin:$PATH
B=$SRC/build$suffix; cross=()
if [ -n "$CROSS" ]; then
    mkdir -p "$OUT"
    cat > "$OUT/virgl-cross.ini" <<I
[constants]
common = ['--target=$CPU-linux-gnu', '--sysroot=$SYSROOT', '-Du64=__u64'] # the header's DMA_BUF_SET_NAME_B needs it
[binaries]
c = 'clang-15'
cpp = 'clang++-15'
ar = 'llvm-ar-15'
strip = 'llvm-strip-15'
pkg-config = 'pkg-config'
[built-in options]
c_args = common
cpp_args = common
c_link_args = common + ['-fuse-ld=lld-15']
cpp_link_args = common + ['-fuse-ld=lld-15']
[properties]
sys_root = '$SYSROOT'
pkg_config_libdir = ['$SYSROOT/usr/lib/$CPU-linux-gnu/pkgconfig', '$SYSROOT/usr/share/pkgconfig']
needs_exe_wrapper = true
[host_machine]
system = 'linux'
cpu_family = '$CPU'
cpu = '$CPU'
endian = 'little'
I
    cross=(--cross-file "$OUT/virgl-cross.ini")
fi
[ -f "$B/build.ninja" ] || meson setup "$B" "$SRC" --prefix="$HOST" --libdir="lib/$CPU-linux-gnu" "${cross[@]}" \
    -Dvenus=true -Dplatforms=egl -Dbuildtype=release
ninja -C "$B" -j "$JOBS" install
