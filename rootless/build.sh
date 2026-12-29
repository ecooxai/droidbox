#!/bin/bash
# Builds the no-root engine. usage: rootless/build.sh [x86_64|arm64]...
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
NDK=${ANDROID_NDK:-$DBX_WORK/sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64/bin
for a in "${@:-$DBX_ARCH}"; do
    o=$DBX_WORK/rootless/$a; mkdir -p "$o"
    atomics=; [ "$a" = arm64 ] && atomics=-mno-outline-atomics
    "$NDK/clang" $atomics --target="${a/arm64/aarch64}-linux-android24" -std=gnu11 -O2 -g -Wall -Wextra -Werror -Wno-gnu-zero-variadic-macro-arguments \
        -ffreestanding -fno-builtin -fno-stack-protector -mno-implicit-float -fno-pic -fno-pie -mcmodel=large -static -nostdlib -Wl,--image-base=0x1000000000 \
        -Wl,-z,max-page-size=16384 "$DBX_REPO/rootless/engine.c" -o "$o/engine"
    "$NDK/clang" --target="${a/arm64/aarch64}-linux-android30" -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-parentheses \
        "$DBX_REPO/rootless/guest/audio_service.c" -o "$o/audio_service"
    echo "built $o/engine, audio_service"
done
