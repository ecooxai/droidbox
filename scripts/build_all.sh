#!/bin/bash
# From nothing to out/x86_64/droidbox-linux-x86_64, the folder to run or copy to another machine.
set -euo pipefail
cd "$(dirname "$0")"
./fetch_sources.sh
./build_virgl.sh
./build_guest.sh
./build_agent.sh
./build_mesa.sh
./build_host.sh
./build_release.sh --package
