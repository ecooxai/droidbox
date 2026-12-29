#!/bin/bash
# Puts a camera into an unpacked Android 11 root: a 64-bit camera server, Android's own camera provider, and droidbox's driver for it.
# usage: rootless/camera.sh ROOT, before prepare.sh. Needs rootless/build.sh.
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
R=${1:?usage: camera.sh ROOT}; O=$DBX_WORK/rootless/$DBX_ARCH
. "$DBX_REPO/rootless/image30.sh"
if [ "$DBX_ARCH" = arm64 ]; then
    take_programs bin/cameraserver # for the libraries it needs
    [ -f "$O/camera/cameraserver" ] || "$DBX_REPO/rootless/camera_server.sh" "$R"
    cp "$O/camera/cameraserver" "$R/system/bin/"; cp "$O/camera/libcameraservice.so" "$R/system/lib64/"
    chmod 755 "$R/system/bin/cameraserver"; chmod 644 "$R/system/lib64/libcameraservice.so"
else # that image has a 32-bit one as well
    [ -f "$O/camera/cameraserver" ] || "$DBX_REPO/rootless/camera_server.sh" "$R"
    cp "$O/camera/cameraserver" "$R/system/bin/"; cp "$O"/camera/*.so "$R/system/lib64/"
    # The media server likewise: it plays and records files for apps
    [ -f "$O/media/mediaserver" ] || "$DBX_REPO/rootless/media_server.sh" "$R"
    cp "$O/media/mediaserver" "$R/system/bin/"; cp "$O"/media/*.so "$R/system/lib64/"
    chmod 644 "$R"/system/lib64/{libmediaplayerservice,android.hardware.cas*}.so
    chmod 755 "$R"/system/bin/{camera,media}server; chmod 644 "$R"/system/lib64/*camera*.so "$R"/system/lib64/lib{exif,yuv}.so
fi
# See guest/media_server/camera_frames.cpp
[ -f "$O/frames/libdroidbox_frames.so" ] || "$DBX_REPO/rootless/camera_frames.sh" "$R"
cp "$O/frames/libdroidbox_frames.so" "$R/system/lib64/"; chmod 644 "$R/system/lib64/libdroidbox_frames.so"
rc=$R/system/etc/init/mediaserver.rc
if grep -q LD_PRELOAD "$rc"; then sed -i 's/setenv LD_PRELOAD .*/setenv LD_PRELOAD libdroidbox_media.so:libdroidbox_frames.so/' "$rc"
else sed -i '/^service media /a\    setenv LD_PRELOAD libdroidbox_frames.so' "$rc"; fi
# An app may not raise this limit, and init gives up on a service when that fails
sed -i "/rlimit rtprio/d" "$R/system/etc/init/cameraserver.rc"
# The provider, which loads camera.droidbox.so
for l in hw/android.hardware.camera.provider@2.4-impl android.hardware.camera.provider@2.4-{legacy,external} \
    camera.device@{1.0,3.2,3.3,3.4,3.4-external,3.5,3.5-external,3.6-external}-impl; do
    debugfs -R "dump /lib64/$l.so $R/vendor/lib64/$l.so" "$D/vendor.img" 2>/dev/null
    [ -s "$R/vendor/lib64/$l.so" ] || { echo "not in the image: $l" >&2; exit 1; }
    chmod 644 "$R/vendor/lib64/$l.so"
done
cp "$O/camera.droidbox.so" "$R/vendor/lib64/hw/"
sed -i '/^ro\.hardware\.camera=/d' "$R/vendor/build.prop"; echo ro.hardware.camera=droidbox >> "$R/vendor/build.prop"
# The program is droidbox's audio service, which can offer others too
cat > "$R/vendor/etc/init/droidbox-camera.rc" <<'RC'
service vendor.camera-provider-2-4 /vendor/bin/hw/android.hardware.audio.service android.hardware.camera.provider@2.4.so android.hardware.camera.provider@2.4::ICameraProvider legacy/0
    class hal
    user cameraserver
    group audio camera input drmrpc
RC
cat > "$R/vendor/etc/vintf/manifest/android.hardware.camera.provider@2.4.xml" <<'XML'
<manifest version="1.0" type="device">
    <hal format="hidl">
        <name>android.hardware.camera.provider</name>
        <transport>hwbinder</transport>
        <fqname>@2.4::ICameraProvider/legacy/0</fqname>
    </hal>
</manifest>
XML
chmod 644 "$R/vendor/etc/init/droidbox-camera.rc" "$R/vendor/etc/vintf/manifest/android.hardware.camera.provider@2.4.xml"
python3 -I "$DBX_REPO/scripts/media_profiles.py" "$R/vendor/etc"
# A camera on each side
cat > "$R/vendor/etc/permissions/droidbox-camera.xml" <<'XML'
<permissions>
    <feature name="android.hardware.camera" />
    <feature name="android.hardware.camera.any" />
    <feature name="android.hardware.camera.front" />
</permissions>
XML
chmod 644 "$R/vendor/etc/permissions/droidbox-camera.xml" "$R"/vendor/etc/media_profiles_*.xml
echo "camera added"
