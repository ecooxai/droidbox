# Shared by the build scripts. Work files (sources, root, SDK-free toolchain) are outside the repository.
DBX_REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
DBX_WORK=${DBX_WORK:-$HOME/droidbox-work}
DBX_ARCH=${DBX_ARCH:-x86_64}
JOBS=${JOBS:-$(nproc)}
AOSP=$DBX_WORK/aosp
OUT=$DBX_WORK/out/$DBX_ARCH
case $DBX_ARCH in
x86_64) CPU=x86_64; suffix=; PLATFORM=linux/amd64 ;;
arm64) CPU=aarch64; suffix=-arm64; PLATFORM=linux/arm64 ;;
*) echo "DBX_ARCH must be x86_64 or arm64" >&2; exit 1 ;;
esac
ROOTFS=$DBX_WORK/rootfs$suffix
HOST=$DBX_WORK/host$suffix           # the Linux host's programs
SYSROOT=$DBX_WORK/sysroot$suffix     # Ubuntu's libraries for them, when building for another processor
CROSS=; [ "$(uname -m)" = "$CPU" ] || CROSS=1
DBX_IMAGE=${DBX_IMAGE:-droidbox$suffix}
# redroid 16.0.0 64-bit only
BASE_IMAGE=redroid/redroid@sha256:7b1e389bd15f37af3bcd06138f5b2ffa7cfba4332bd5ef54c53e99c2f160a15b
