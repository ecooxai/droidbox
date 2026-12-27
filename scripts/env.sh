# Shared by the build scripts. Work files (sources, root, SDK-free toolchain) are outside the repository.
DBX_REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
DBX_WORK=${DBX_WORK:-$HOME/droidbox-work}
DBX_ARCH=${DBX_ARCH:-x86_64}
JOBS=${JOBS:-$(nproc)}
AOSP=$DBX_WORK/aosp
OUT=$DBX_WORK/out/$DBX_ARCH
