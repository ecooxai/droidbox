#!/bin/bash
# Builds the camera server of Android 11 as a 64-bit program from Android's own sources. Every image for x86_64 has it as a 32-bit
# one, which the engine cannot run, and Google's for arm64 is older than redroid's libraries, which it does not fit.
# usage: rootless/camera_server.sh ROOT; the result: ~/droidbox-work/rootless/ARCH/camera/{cameraserver,*.so}
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
O=$DBX_WORK/rootless/$DBX_ARCH/camera
. "$DBX_REPO/rootless/native30.sh"
C=$S/av/services/camera/libcameraservice; CXX+=(-I"$C")
aidl "$S/av/camera/aidl" $(cd "$S/av/camera/aidl" && find . -name '*.aidl' ! -name ICamera.aidl ! -name ICameraClient.aidl -printf '%P\n')
aidl "$S/native/libs/sensorprivacy/aidl" android/hardware/ISensorPrivacy{Listener,Manager}.aidl
sources=$(sed -n '/srcs: \[/,/\]/s/.*"\(.*\.cpp\)".*/\1/p' "$C/Android.bp" | grep -vE 'DepthPhotoProcessor')
compile $(printf "$C/%s " $sources) "$DBX_REPO/rootless/guest/camera_server/depth.cpp" "$G"/android/hardware/ISensorPrivacy{Listener,Manager}.cpp "$S/av/camera/cameraserver/main_cameraserver.cpp"


# The libraries that cameraserver may load, beside those of the root's /system/lib64
objects=()
for f in $sources; do objects+=("$O/obj/$(basename "$f" .cpp).o"); done
own=(android.frameworks.cameraservice.{common@2.0,device@2.0,service@2.0,service@2.1} android.hardware.camera.common@1.0
    android.hardware.camera.device@{1.0,3.2,3.3,3.4,3.5,3.6} android.hardware.camera.provider@{2.4,2.5,2.6} libexif libyuv)
libs=(); for l in "${own[@]}"; do cp "$K/$l.so" "$O/"; libs+=("$O/$l.so"); done
"${LINK[@]}" -shared -Wl,-z,defs -Wl,-soname,libcameraservice.so "${objects[@]}" "$O"/obj/{depth,ISensorPrivacyListener,ISensorPrivacyManager}.o \
    "${libs[@]}" $(printf -- '-l%s ' base ui log utilscallstack utils binder cutils media mediautils camera_client camera_metadata fmq gui hardware hidlbase jpeg media_codeclist media_omx sensorprivacy stagefright stagefright_foundation xml2 c++) -lc -lm -ldl "$RT" -o "$O/libcameraservice.so"
"${LINK[@]}" -pie "$O/obj/main_cameraserver.o" -lcameraservice -lhidlbase -lbinder -lutils -llog -lc++ -lc -o "$O/cameraserver"
echo "built $O/cameraserver"
