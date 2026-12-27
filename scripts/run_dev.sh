#!/bin/bash
# Development run on display :100 with the image droidbox:dev and data in the work directory.
set -euo pipefail
. "$(dirname "$0")/env.sh"
install -m 755 "$DBX_REPO/host/droidbox" "$DBX_WORK/host/droidbox"
export DISPLAY=${DISPLAY_OVERRIDE:-:100} DROIDBOX_FPS=1
export DROIDBOX_IMAGE=${DROIDBOX_IMAGE:-droidbox:dev} DROIDBOX_DATA=${DATA:-$DBX_WORK/data} DROIDBOX_RUN=$DBX_WORK/run
exec "$DBX_WORK/host/droidbox" "${1:-start}"
