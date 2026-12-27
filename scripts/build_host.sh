#!/bin/bash
set -euo pipefail
. "$(dirname "$0")/env.sh"
mkdir -p "$DBX_WORK/host/bin"
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I"$DBX_REPO/guest/include" "$DBX_REPO/host/droidbox.c" \
    $(pkg-config --cflags --libs sdl2) -lpthread -o "$DBX_WORK/host/bin/droidbox-window"
echo "built $DBX_WORK/host/bin/droidbox-window"
cc -std=gnu11 -O2 -Wall -Wextra -Wno-missing-field-initializers -Werror -I"$DBX_REPO/guest/include" "$DBX_REPO/host/droidbox-gpu.c" \
    -lvulkan -lpthread -o "$DBX_WORK/host/bin/droidbox-gpu"
echo "built $DBX_WORK/host/bin/droidbox-gpu"
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I"$DBX_REPO/guest/include" "$DBX_REPO/host/droidbox-audio.c" \
    $(pkg-config --cflags --libs libpulse-simple) -lpthread -o "$DBX_WORK/host/bin/droidbox-audio"
echo "built $DBX_WORK/host/bin/droidbox-audio"
cc -std=gnu11 -O3 -Wall -Wextra -Werror -I"$DBX_REPO/guest/include" "$DBX_REPO/host/droidbox-camera.c" \
    -lyuv -lturbojpeg -lpthread -lm -o "$DBX_WORK/host/bin/droidbox-camera"
echo "built $DBX_WORK/host/bin/droidbox-camera"
