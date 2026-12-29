#!/bin/bash
# The release: a slimmer image with Firefox Nightly and a file manager. With --package, also a folder that runs
# from anywhere.
set -euo pipefail
. "$(dirname "$0")/env.sh"
"$DBX_REPO/scripts/build_image.sh"
"$DBX_REPO/scripts/fetch_apps.sh"
LIB=${DBX_ARCH/arm64/arm64-v8a} # Android's name in apks; on disk it is the plain one
CTX=${OUT:?}/release-image; rm -rf "${OUT:?}/release-image"; mkdir -p "$CTX/app"
for a in FirefoxNightly MaterialFiles; do
    mkdir -p "$CTX/app/$a/lib/$DBX_ARCH"
    cp "$DBX_WORK/dl/apps$suffix/$a.apk" "$CTX/app/$a/$a.apk"
    # Android does not unpack the libraries of preinstalled apps.
    unzip -q -j "$CTX/app/$a/$a.apk" "lib/$LIB/*.so" -d "$CTX/app/$a/lib/$DBX_ARCH"
done
find "$CTX/app" -type d -exec chmod 755 {} +; find "$CTX/app" -type f -exec chmod 644 {} +
printf 'FROM %s\nCOPY --chown=0:0 app /system/product/app\n' "$DBX_IMAGE:dev" > "$CTX/Dockerfile"
docker build -q --platform "$PLATFORM" -t "$DBX_IMAGE:release-full" "$CTX" >/dev/null
# One flat layer, so that what is removed also takes no space.
c=$(docker create --platform "$PLATFORM" "$DBX_IMAGE:release-full"); trap 'docker rm "$c" >/dev/null' EXIT
docker export "$c" | python3 -I "$DBX_REPO/scripts/tar_without.py" "$DBX_REPO/image/remove.txt" |
    docker import --platform "$PLATFORM" -c 'ENTRYPOINT ["/init","qemu=1","androidboot.hardware=redroid"]' - "$DBX_IMAGE:release"
if [ "${1:-}" = --package ]; then
    D=$OUT/droidbox-linux-$DBX_ARCH; rm -rf "${OUT:?}/droidbox-linux-$DBX_ARCH"; mkdir -p "$D"
    cp -r "$HOST/bin" "$HOST/libexec" "$HOST/lib" "$D/"
    install -m 755 "$DBX_REPO/host/droidbox" "$D/droidbox"
    docker save "$DBX_IMAGE:release" | zstd -T0 -10 -q -o "$D/android.tar.zst"
    du -sh "$D"
fi
