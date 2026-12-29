#!/bin/bash
# Unpacks the Android 11 image and makes it ready for the no-root engine. usage: rootless/build_root.sh [lite]
# The result: ~/droidbox-work/rootless/ARCH/root (or root-lite). Needs scripts/build_guest.sh, scripts/build_agent.sh and rootless/build.sh.
set -euo pipefail
. "$(dirname "$0")/../scripts/env.sh"
case $DBX_ARCH in
x86_64) IMAGE=redroid/redroid@sha256:60b0810684be4578733a847be3314c50b70f73bc92405b5a627ebe9b633ebb5e ;;
arm64) IMAGE=redroid/redroid@sha256:f070231146ba5043bdb225a1f51c77ef0765c1157131b26cb827078bf536c922 ;;
esac
R=$DBX_WORK/rootless/$DBX_ARCH/root${1:+-$1}
[ ! -e "$R" ] || { chmod -R u+rwX "$R"; rm -rf "${R:?}"; }
mkdir -p "$R"
c=$(docker create --platform "$PLATFORM" "$IMAGE" x); trap 'docker rm "$c" >/dev/null' EXIT
docker export "$c" | tar -x -C "$R" --no-same-owner --exclude=.dockerenv
chmod -R u+rwX "$R"
[ "$DBX_ARCH" != arm64 ] || "$DBX_REPO/rootless/media64.sh" "$R"
"$DBX_REPO/rootless/camera.sh" "$R"
"$DBX_REPO/rootless/prepare.sh" "$R" "$@"
# The apps of the release: Firefox Nightly and the file manager Material Files. Android does not unpack the libraries of preinstalled apps.
"$DBX_REPO/scripts/fetch_apps.sh" >/dev/null
for a in FirefoxNightly MaterialFiles; do
    d=$R/system/product/app/$a; mkdir -p "$d/lib/$DBX_ARCH"; cp "$DBX_WORK/dl/apps$suffix/$a.apk" "$d/"
    unzip -q -j "$d/$a.apk" "lib/${DBX_ARCH/arm64/arm64-v8a}/*.so" -d "$d/lib/$DBX_ARCH"
    chmod -R u=rwX,go=rX "$d"
done
echo "built $R, $(du -sm "$R" | cut -f1) MB"
