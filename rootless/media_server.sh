#!/bin/bash
# Builds the media server of Android 11 (MediaPlayer, MediaRecorder) as a 64-bit program for x86_64, as camera_server.sh does it
# for the camera. usage: rootless/media_server.sh [ROOT]; the result: ~/droidbox-work/rootless/x86_64/media/{mediaserver,*.so}
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
O=$DBX_WORK/rootless/x86_64/media
. "$DBX_REPO/rootless/native30.sh"
M=$S/av/media; P=$M/libmediaplayerservice; F=$M/libstagefright
aidl "$M/libmedia/aidl" android/IMediaExtractorService.aidl
aidl "$M/libaudioclient/aidl" android/media/{IAudioRecord,IAudioTrackCallback,ICaptureStateListener,IPlayer}.aidl
aidl "$S/native/libs/binder/aidl" android/content/pm/{IPackageManagerNative,IPackageChangeObserver,PackageChangeEvent}.aidl
mkdir -p "$G/ndk"; "$AIDL" --lang=ndk -I "$M/libmedia/aidl" -h "$G/ndk" -o "$G/ndk" "$M"/libmedia/aidl/android/media/*Resource*.aidl
aidl "$S/av/camera/aidl" $(cd "$S/av/camera/aidl" && find . -name '*.aidl' ! -name ICamera.aidl ! -name ICameraClient.aidl -printf '%P\n')
CXX+=(-I"$DBX_REPO/rootless/guest/media_server" -I"$M/libdatasource/include" -I"$S/boringssl/src/include" -I"$G/ndk" -I"$P" -I"$P/include" -I"$P/nuplayer" -I"$P/nuplayer/include" -I"$P/datasource/include" -I"$M" -I"$F" -I"$F/include" -I"$F/httplive" -I"$F/mpeg2ts"
    -I"$F/rtsp" -I"$F/timedtext" -I"$F/webm" -I"$S/av/services/mediaresourcemanager" -I"$M/codec2/hidl/client/include" -I"$M/codec2/core/include"
    -I"$M/codec2/vndk/include" -I"$S/av/drm/libmediadrm/include/mediadrm" -D__STDINT_LIMITS)
cpp() { sed -n '/srcs: \[/,/\]/s/.*"\(.*\.cpp\)".*/\1/p' "$1/Android.bp" | grep -vE '_test|ForAppProc' | sort -u | sed "s#^#$1/#"; }
sources=$(for d in "$P" "$P/nuplayer" "$P/datasource" "$F/rtsp" "$F/timedtext" "$F/webm" "$F/httplive" "$F/mpeg2ts" "$F/id3" "$S/av/services/mediaresourcemanager"; do cpp "$d"; done; echo "$F/MetaDataUtils.cpp"; find "$G/ndk" -name '*.cpp')
compile $sources "$M"/mediaserver/{main_mediaserver,register}.cpp
objects=(); for f in $sources; do objects+=("$O/obj/$(basename "$f" .cpp).o"); done
own=(android.hardware.cas@1.0 android.hardware.cas.native@1.0); libs=()
for l in "${own[@]}"; do cp "$K/$l.so" "$O/"; libs+=("$O/$l.so"); done
"${LINK[@]}" -shared -Wl,-z,defs -Wl,-soname,libmediaplayerservice.so "${objects[@]}" \
    "${libs[@]}" -l:android.hidl.allocator@1.0.so -lhidlmemory -l:android.hardware.media.omx@1.0.so $(printf -- '-l%s ' base audioclient audiofoundation binder binder_ndk camera_client codec2_client crypto cutils datasource drmframework gui hidlbase log media media_codeclist media_omx mediadrm mediametrics mediandk mediautils memunreachable netd_client powermanager stagefright stagefright_foundation ui utils c++) \
    -lc -lm -ldl "$RT" -o "$O/libmediaplayerservice.so"
"${LINK[@]}" -pie "$O"/obj/{main_mediaserver,register}.o -L"$ROOT/system/apex/com.android.art/lib64" -lmediaplayerservice -landroidicu -lhidlbase -lbinder -lutils -llog -lc++ -lc -o "$O/mediaserver"
echo "built $O/mediaserver"
