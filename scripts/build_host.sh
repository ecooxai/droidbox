#!/bin/bash
# The programs that run on a Linux host next to the guest.
set -euo pipefail
. "$(dirname "$0")/env.sh"
CC=(cc) PKG=(pkg-config)
if [ -n "$CROSS" ]; then
    CC=(clang-15 "--target=$CPU-linux-gnu" "--sysroot=$SYSROOT" -fuse-ld=lld-15 -Wno-unused-command-line-argument)
    PKG=(env "PKG_CONFIG_LIBDIR=$SYSROOT/usr/lib/$CPU-linux-gnu/pkgconfig:$SYSROOT/usr/share/pkgconfig"
        "PKG_CONFIG_SYSROOT_DIR=$SYSROOT" pkg-config)
fi
mkdir -p "$HOST/bin"
build() { # NAME SOURCE, compiler options and libraries...
    local n=droidbox-$1 src=$2; shift 2
    "${CC[@]}" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$DBX_REPO/guest/include" "$DBX_REPO/host/$src.c" "$@" \
        -lpthread -o "$HOST/bin/$n.new"
    mv "$HOST/bin/$n.new" "$HOST/bin/$n"
    echo "built $HOST/bin/$n"
}
sdl=$("${PKG[@]}" --cflags --libs sdl2); pulse=$("${PKG[@]}" --cflags --libs libpulse-simple)
pids=()
# shellcheck disable=SC2086
{ build window droidbox $sdl & pids+=($!)
  build gpu droidbox-gpu -Wno-missing-field-initializers -lvulkan & pids+=($!)
  build audio droidbox-audio $pulse & pids+=($!)
  build camera droidbox-camera -O3 -lyuv -lturbojpeg -lm & pids+=($!); }
for p in "${pids[@]}"; do wait "$p"; done
