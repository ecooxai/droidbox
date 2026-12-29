#!/bin/bash
# From nothing to out/ARCH/droidbox-linux-ARCH, the folder to run or copy to another machine.
set -euo pipefail
cd "$(dirname "$0")"
./fetch_sources.sh
./build_virgl.sh
./build_guest.sh
./build_agent.sh
./build_overlay.sh
./build_mesa.sh
./build_host.sh
./build_release.sh --package
