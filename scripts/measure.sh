#!/bin/bash
# measure.sh SECONDS: CPU (100% = one core) and memory of droidbox's parts, and the window's frame rate.
# Memory is PSS, which counts shared pages once.
set -euo pipefail
. "$(dirname "$0")/env.sh"
S=${1:-5}; RUN=$DBX_WORK/run
CG=/sys/fs/cgroup/system.slice/docker-$(docker inspect -f '{{.Id}}' droidbox).scope
android() { awk '/^usage_usec/{print $2}' "$CG/cpu.stat"; }
tree() { local p; echo "$1"; for p in $(pgrep -P "$1" || true); do tree "$p"; done; }
ticks() { local t=0 p; for p in $(tree "$1"); do t=$((t + $(sed 's/.*) //' "/proc/$p/stat" 2>/dev/null | awk '{print $12+$13}'))); done; echo $t; }
pss() { local p; for p in $(tree "$1"); do sudo cat "/proc/$p/smaps_rollup" 2>/dev/null || true; done | awk '/^Pss:/{s+=$2} END{printf "%d", s/1024}'; }
declare -A T0; A0=$(android)
for n in window gpu venus; do [ -f "$RUN/$n.pid" ] && T0[$n]=$(ticks "$(cat "$RUN/$n.pid")"); done
sleep "$S"
A1=$(android)
printf '%-8s %7s %9s\n' part 'cpu %' 'mem MiB'
printf '%-8s %7.1f %9d\n' android "$(echo "($A1-$A0)/$S/10000" | bc -l)" "$(awk '/^(anon|shmem) /{s+=$2} END{print s/1048576}' "$CG/memory.stat" | cut -d. -f1)"
for n in "${!T0[@]}"; do
    p=$(cat "$RUN/$n.pid"); printf '%-8s %7.1f %9d\n' "$n" "$(echo "($(ticks "$p")-${T0[$n]})/$S" | bc -l)" "$(pss "$p")"
done
grep -a fps "$RUN/window.log" | tail -n "$S" | awk '{s+=$2} END{printf "fps      %7.1f\n", s/NR}'
nvidia-smi --query-gpu=utilization.gpu,memory.used --format=csv,noheader 2>/dev/null | sed 's/^/gpu      /' || true
