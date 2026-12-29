# Sourced by the scripts that build Android 11's 64-bit servers from Android's own sources: gets the sources and
# offers `compile FILES` (into $O/obj) and `link`. $O is where the caller wants the result.
S=$DBX_WORK/aosp11; ROOT=${1:-$DBX_WORK/rootless/$DBX_ARCH/root}
AIDL=${ANDROID_HOME:-$DBX_WORK/sdk}/build-tools/30.0.3/aidl
NDK=${ANDROID_NDK:-$DBX_WORK/sdk/ndk/28.2.13676358}/toolchains/llvm/prebuilt/linux-x86_64
mkdir -p "$S" "$O"/{gen,obj}
get() { # FOLDER TAG PROJECT PATTERNS...
    [ ! -f "$S/$1/.git/droidbox" ] || return 0
    rm -rf "${S:?}/$1"; local d=$S/$1
    git -c advice.detachedHead=false clone -q --depth 1 -b "$2" --filter=blob:none --no-checkout "https://android.googlesource.com/platform/$3" "$d"
    git -C "$d" sparse-checkout set --no-cone "${@:4}"
    git -C "$d" -c advice.detachedHead=false checkout -q; : > "$d/.git/droidbox"
}
T=android-11.0.0_r48; pids=()
get av $T frameworks/av /camera/ /services/camera/ /services/mediaresourcemanager/ /media/libmediaplayerservice/ /media/libstagefright/ /media/mediaserver/ /include/ '*.h' '*.aidl' & pids+=($!)
get native $T frameworks/native '*.h' '*.aidl' /libs/binderthreadstate/ & pids+=($!)
get core $T system/core '*.h' & pids+=($!)
get media $T system/media '*.h' /camera/ & pids+=($!)
get libhardware $T hardware/libhardware '*.h' & pids+=($!)
get hidl $T system/libhidl '*.h' & pids+=($!)
get fmq $T system/libfmq '*.h' & pids+=($!)
get boringssl $T external/boringssl /src/include/ & pids+=($!)
# What the first release after it keeps of Android 11 for vendors: the headers made from interface descriptions, and libraries
get vndk android-12.0.0_r1 prebuilts/vndk/v30 /x86_64/include/ /x86_64/arch-x86_64/ & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done

V=$S/vndk/x86_64/include
G=$O/gen; rm -rf "$G"; mkdir -p "$G"
aidl() { # SOURCE FOLDER, FILES below it...
    local d=$1; shift
    for f in "$@"; do
        if grep -qE '^parcelable [^{]*;' "$d/$f"; then continue; fi
        mkdir -p "$G/$(dirname "$f")"
        "$AIDL" --lang=cpp -I "$S/av/camera/aidl" -I "$S/native/libs/sensorprivacy/aidl" -I "$S/native/aidl/gui" -I "$S/av/media/libmedia/aidl" -I "$S/av/media/libaudioclient/aidl" -I "$S/native/libs/binder/aidl" -h "$G" -o "$G" "$d/$f"
    done
}
I=(-I"$DBX_REPO/rootless/guest/camera_server" -I"$G" -I"$S/av/camera/include" -I"$S/av/camera/include/camera" -I"$S/media/private/camera/include"
    -I"$S/media/camera/include" -I"$S/media/audio/include" -I"$S/av/include" -I"$S/av/media/utils/include" -I"$S/av/media/libmedia/include"
    -I"$S/av/media/libmediahelper/include" -I"$S/av/media/libaudioclient/include" -I"$S/av/media/libaudiofoundation/include"
    -I"$S/av/media/libstagefright/include" -I"$S/av/media/libstagefright/foundation/include" -I"$S/av/media/libmediametrics/include"
    -I"$S/av/media/ndk/include" -I"$S/av/media/ndk" -I"$S/av/drm/libmediadrm/interface" -I"$S/av/drm/libmediadrm/include"
    -I"$S/native/include" -I"$S/native/include/media/openmax" -I"$S/native/libs/sensorprivacy/include" -I"$S/native/libs/binderthreadstate/include"
    -I"$S/native/libs/binder/include" -I"$S/native/libs/gui/include" -I"$S/native/libs/ui/include" -I"$S/native/libs/math/include"
    -I"$S/native/libs/nativebase/include" -I"$S/native/libs/nativewindow/include" -I"$S/native/libs/arect/include"
    -I"$S/native/opengl/include" -I"$S/native/headers/media_plugin" -I"$S/native/headers/media_plugin/media/openmax" -I"$S/native/libs/binder/ndk/include_ndk" -I"$S/native/libs/binder/ndk/include_platform"
    -I"$S/native/libs/gralloc/types/include" -I"$S/core/libbacktrace/include" -I"$V/system/libhwbinder/include" -I"$S/core/base/include" -I"$S/core/liblog/include" -I"$S/core/libutils/include" -I"$S/core/libcutils/include"
    -I"$S/core/libsystem/include" -I"$S/core/libprocessgroup/include" -I"$S/core/include" -I"$S/libhardware/include"
    -I"$S/hidl/base/include" -I"$S/hidl/libhidlmemory/include" -I"$S/hidl/transport/include" -I"$S/hidl/transport/token/1.0/utils/include" -I"$S/fmq/include" -I"$S/fmq/base"
    -I"$V/external/libexif" -I"$V/external/libjpeg-turbo" -I"$V/external/libyuv/files/include" -I"$V/external/libyuv/include" -I"$V/external/libxml2/include")
while read -r d; do I+=(-I"$d"); done < <(find "$V/out" -type d \( -name gen -o -path "*/gen/include" \))
CXX=(clang++-15 --target=${DBX_ARCH/arm64/aarch64}-linux-android30 --sysroot="$NDK/sysroot" -std=gnu++17 -nostdinc++ -isystem "$V/external/libcxx/include"
    -isystem "$V/external/libcxxabi/include" -O2 -fPIC -fvisibility=default -fno-exceptions -fno-rtti -DNDEBUG -DPAGE_SIZE=4096 -w
    -D_LIBCPP_ENABLE_THREAD_SAFETY_ANNOTATIONS -ferror-limit=8 "${I[@]}")
build() { local o=$O/obj/$(basename "$1" .cpp).o; "${CXX[@]}" -c "$1" -o "$o.new" 2> "$o.log" && mv "$o.new" "$o" || { echo "== $1"; head -${LINES_SHOWN:-6} "$o.log"; return 1; }; }
compile() {
    local failed=0 pids=() f p
    for f in "$@"; do
        while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n || true; done
        build "$f" & pids+=($!)
    done
    for p in "${pids[@]}"; do wait "$p" || failed=$((failed + 1)); done
    [ $failed = 0 ] || { echo "$failed files failed"; exit 1; }
}
L=$ROOT/system/lib64; K=$S/vndk/x86_64/arch-x86_64/shared/vndk-core
[ "$DBX_ARCH" = x86_64 ] || K=$L # there the root has them, see camera.sh
RT=$(find "$NDK/lib/clang" -name "libclang_rt.builtins-${DBX_ARCH/arm64/aarch64}-android.a")
LINK=("${CXX[@]}" -fuse-ld=lld-15 -nostdlib++ -nodefaultlibs -Wl,-z,max-page-size=4096 -Wl,--allow-shlib-undefined -s -L"$O" -L"$L")
