#!/bin/bash
set -euo pipefail
. "$(dirname "$0")/env.sh"
mkdir -p "$DBX_WORK/host/bin"
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I"$DBX_REPO/guest/include" "$DBX_REPO/host/droidbox.c" \
    $(pkg-config --cflags --libs sdl2) -lpthread -o "$DBX_WORK/host/bin/droidbox-window"
echo "built $DBX_WORK/host/bin/droidbox-window"
