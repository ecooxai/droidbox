#!/bin/bash
# Builds guest/media_server/camera_frames.cpp for DBX_ARCH. usage: rootless/camera_frames.sh ROOT
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
O=$DBX_WORK/rootless/$DBX_ARCH/frames
. "$DBX_REPO/rootless/native30.sh"
C=$S/av/media/codec2
CXX+=(-ffunction-sections -fdata-sections -I"$C/sfplugin" -I"$C/sfplugin/include" -I"$C/core/include" -I"$C/vndk/include" -I"$C/vndk/internal" -I"$C/hidl/client/include" -I"$S/av/media/libstagefright/include")
compile "$DBX_REPO/rootless/guest/media_server/camera_frames.cpp"
echo "{ global: _ZN7android21GraphicMetadataBuffer10asC2BufferEv; local: *; };" > "$O/only"
"${LINK[@]}" -shared -Wl,--gc-sections -Wl,--version-script="$O/only" -Wl,-z,defs -Wl,-soname,libdroidbox_frames.so "$O/obj/camera_frames.o" -lcodec2 -lcodec2_vndk -lmedia_omx -lstagefright_foundation -lui -lutils -llog -lc++ -lc \
    "$RT" -o "$O/libdroidbox_frames.so"
echo "built $O/libdroidbox_frames.so"
