#!/bin/bash
# Builds the camera server of Android 11 as a 64-bit program for x86_64 from Android's own sources, since every image for that
# processor has it as a 32-bit one, which the engine cannot run. (arm64's comes from an image, see media64.sh.)
# usage: rootless/camera_server.sh; the result: ~/droidbox-work/rootless/x86_64/camera/{cameraserver,*.so}
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
S=$DBX_WORK/aosp11; O=$DBX_WORK/rootless/x86_64/camera; ROOT=${1:-$DBX_WORK/rootless/x86_64/root}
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
get av $T frameworks/av /camera/ /services/camera/ /include/ '*.h' '*.aidl' & pids+=($!)
get native $T frameworks/native '*.h' '*.aidl' /libs/binderthreadstate/ & pids+=($!)
get core $T system/core '*.h' & pids+=($!)
get media $T system/media '*.h' /camera/ & pids+=($!)
get libhardware $T hardware/libhardware '*.h' & pids+=($!)
get hidl $T system/libhidl '*.h' & pids+=($!)
get fmq $T system/libfmq '*.h' & pids+=($!)
# What the first release after it keeps of Android 11 for vendors: the headers made from interface descriptions, and libraries
get vndk android-12.0.0_r1 prebuilts/vndk/v30 /x86_64/include/ /x86_64/arch-x86_64/ & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done

C=$S/av/services/camera/libcameraservice; V=$S/vndk/x86_64/include
G=$O/gen; rm -rf "$G"; mkdir -p "$G"
aidl() { # SOURCE FOLDER, FILES below it...
    local d=$1; shift
    for f in "$@"; do
        if grep -qE '^parcelable [^{]*;' "$d/$f"; then continue; fi
        mkdir -p "$G/$(dirname "$f")"
        "$AIDL" --lang=cpp -I "$S/av/camera/aidl" -I "$S/native/libs/sensorprivacy/aidl" -I "$S/native/aidl/gui" -h "$G" -o "$G" "$d/$f"
    done
}
aidl "$S/av/camera/aidl" $(cd "$S/av/camera/aidl" && find . -name '*.aidl' ! -name ICamera.aidl ! -name ICameraClient.aidl -printf '%P\n')
aidl "$S/native/libs/sensorprivacy/aidl" android/hardware/ISensorPrivacy{Listener,Manager}.aidl

I=(-I"$C" -I"$DBX_REPO/rootless/guest/camera_server" -I"$G" -I"$S/av/camera/include" -I"$S/av/camera/include/camera" -I"$S/media/private/camera/include"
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
    -I"$S/hidl/base/include" -I"$S/hidl/transport/include" -I"$S/hidl/transport/token/1.0/utils/include" -I"$S/fmq/include" -I"$S/fmq/base"
    -I"$V/external/libexif" -I"$V/external/libjpeg-turbo" -I"$V/external/libyuv/files/include" -I"$V/external/libyuv/include" -I"$V/external/libxml2/include")
while read -r d; do I+=(-I"$d"); done < <(find "$V/out" -type d \( -name gen -o -path "*/gen/include" \))
CXX=(clang++-15 --target=x86_64-linux-android30 --sysroot="$NDK/sysroot" -std=gnu++17 -nostdinc++ -isystem "$V/external/libcxx/include"
    -isystem "$V/external/libcxxabi/include" -O2 -fPIC -fvisibility=default -fno-exceptions -fno-rtti -DNDEBUG -DPAGE_SIZE=4096 -w
    -D_LIBCPP_ENABLE_THREAD_SAFETY_ANNOTATIONS -ferror-limit=8 "${I[@]}")
sources=$(sed -n '/srcs: \[/,/\]/s/.*"\(.*\.cpp\)".*/\1/p' "$C/Android.bp" | grep -vE 'DepthPhotoProcessor')
build() { local o=$O/obj/$(basename "$1" .cpp).o; "${CXX[@]}" -c "$1" -o "$o.new" 2> "$o.log" && mv "$o.new" "$o" || { echo "== $1"; head -${LINES_SHOWN:-6} "$o.log"; return 1; }; }
export -f build 2>/dev/null || true
failed=0; pids=()
for f in $sources; do
    while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n || true; done
    build "$C/$f" & pids+=($!)
done
for p in "${pids[@]}"; do wait "$p" || failed=$((failed + 1)); done
[ $failed = 0 ] || { echo "$failed files failed"; exit 1; }
for f in "$DBX_REPO/rootless/guest/camera_server/depth.cpp" "$G"/android/hardware/ISensorPrivacy{Listener,Manager}.cpp "$S/av/camera/cameraserver/main_cameraserver.cpp"; do build "$f"; done

# The libraries that cameraserver may load, beside those of the root's /system/lib64
L=$ROOT/system/lib64; K=$S/vndk/x86_64/arch-x86_64/shared/vndk-core; objects=()
for f in $sources; do objects+=("$O/obj/$(basename "$f" .cpp).o"); done
own=(android.frameworks.cameraservice.{common@2.0,device@2.0,service@2.0,service@2.1} android.hardware.camera.common@1.0
    android.hardware.camera.device@{1.0,3.2,3.3,3.4,3.5,3.6} android.hardware.camera.provider@{2.4,2.5,2.6} libexif libyuv)
libs=(); for l in "${own[@]}"; do cp "$K/$l.so" "$O/"; libs+=("$O/$l.so"); done
RT=$(find "$NDK/lib/clang" -name libclang_rt.builtins-x86_64-android.a)
LINK=("${CXX[@]}" -fuse-ld=lld-15 -nostdlib++ -nodefaultlibs -Wl,-z,max-page-size=4096 -Wl,--allow-shlib-undefined -s -L"$O" -L"$L")
"${LINK[@]}" -shared -Wl,-z,defs -Wl,-soname,libcameraservice.so "${objects[@]}" "$O"/obj/{depth,ISensorPrivacyListener,ISensorPrivacyManager}.o \
    "${libs[@]}" $(printf -- '-l%s ' base ui log utilscallstack utils binder cutils media mediautils camera_client camera_metadata fmq gui hardware hidlbase jpeg media_codeclist media_omx sensorprivacy stagefright stagefright_foundation xml2 c++) -lc -lm -ldl "$RT" -o "$O/libcameraservice.so"
"${LINK[@]}" -pie "$O/obj/main_cameraserver.o" -lcameraservice -lhidlbase -lbinder -lutils -llog -lc++ -lc -o "$O/cameraserver"
echo "built $O/cameraserver"
