#!/bin/bash
# Builds the Android side modules with the distribution's clang against AOSP's own headers.
set -euo pipefail
. "$(dirname "$0")/env.sh"
CC=${CC:-clang-15}
ROOTFS=$DBX_WORK/rootfs
case $DBX_ARCH in x86_64) ASM=asm-x86 ;; arm64) ASM=asm-arm64 ;; *) echo "unknown arch" >&2; exit 1 ;; esac
TRIPLE=${DBX_ARCH/arm64/aarch64}-linux-android34
mkdir -p "$OUT/stubs" "$OUT/vendor/lib64/hw"

# Libraries to link against come from the root itself.
for l in bootstrap/libc.so bootstrap/libm.so bootstrap/libdl.so liblog.so; do
    [ -f "$OUT/stubs/${l##*/}" ] || sudo cat "$ROOTFS/system/lib64/$l" > "$OUT/stubs/${l##*/}"
done

CFLAGS=(--target="$TRIPLE" -std=gnu11 -O2 -g0 -fPIC -fvisibility=hidden -Wall -Wextra -Werror
    -Wno-unused-command-line-argument -nostdlibinc
    -I"$DBX_REPO/guest/include"
    -isystem "$AOSP/bionic/libc/include"
    -isystem "$AOSP/bionic/libc/kernel/uapi/$ASM" -isystem "$AOSP/bionic/libc/kernel/uapi"
    -isystem "$AOSP/bionic/libc/kernel/android/uapi"
    -isystem "$AOSP/hardware_libhardware/include_all" -isystem "$AOSP/system_core/libcutils/include"
    -isystem "$AOSP/system_media/audio/include"
    -isystem "$AOSP/system_core/libsystem/include" -isystem "$AOSP/system_logging/liblog/include")
LDFLAGS=(-shared -nostdlib -fuse-ld=lld-15 -Wl,-z,defs -Wl,-z,max-page-size=16384 -L"$OUT/stubs" -llog -lc -lm -ldl)

module() { # output, sources...
    local out=$OUT/vendor/lib64/$1; shift
    "$CC" "${CFLAGS[@]}" -Wl,-soname,"${out##*/}" "$@" "${LDFLAGS[@]}" -o "$out" && echo "built ${out#"$OUT"/}"
}

pids=()
module hw/gralloc.droidbox.so "$DBX_REPO"/guest/gralloc/{gralloc,gpu}.c & pids+=($!)
module hw/hwcomposer.droidbox.so "$DBX_REPO"/guest/hwcomposer/hwcomposer.c & pids+=($!)
module hw/audio.primary.droidbox.so "$DBX_REPO"/guest/audio/audio.c & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done
