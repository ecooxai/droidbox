# Shared by the build scripts. Work files (sources, root, SDK-free toolchain) are outside the repository.
DBX_REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
DBX_WORK=${DBX_WORK:-$HOME/droidbox-work}
DBX_ARCH=${DBX_ARCH:-x86_64}
JOBS=${JOBS:-$(nproc)}
AOSP=$DBX_WORK/aosp
OUT=$DBX_WORK/out/$DBX_ARCH
DBX_IMAGE=${DBX_IMAGE:-droidbox}
# redroid 16.0.0 64-bit only
BASE_IMAGE=redroid/redroid@sha256:7b1e389bd15f37af3bcd06138f5b2ffa7cfba4332bd5ef54c53e99c2f160a15b
