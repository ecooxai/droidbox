#!/bin/bash
# usage.sh SERIAL LABEL [SECONDS]: average CPU (100% = one core), RAM of the phone and of the guest, busiest processes, and the emulator's own CPU and the GPU on this computer
cd "${DBX_WORK:-$HOME/droidbox-work}"; s=${3:-15}; A="timeout $((s+15)) sdk/platform-tools/adb -s $1"; P=$(cat emu/dbx-x86.pid)
nvidia-smi --query-gpu=utilization.gpu,memory.used --format=csv,noheader -lms 1000 > android/out/gpu.$$ & g=$!
c0=$(awk '{print $14+$15}' /proc/$P/stat)
$A shell "echo \"== $2 \$(date -u +%T)\"; top -b -n 2 -d $s -m 9 -k %CPU -o PID,USER,RES,%CPU,TIME+,ARGS | awk '/Tasks:/{n++} n==2' | cut -c1-110; grep -E 'MemTotal|MemAvailable' /proc/meminfo; free -m | grep Swap; cat /sys/fs/cgroup/droidbox/memory.current 2>/dev/null | awk '{print \"guest cgroup MB\", \$1/1048576}'"
c1=$(awk '{print $14+$15}' /proc/$P/stat); kill $g
echo "emulator process on this computer: $(( (c1-c0)/s ))% CPU, RSS $(awk '/VmRSS/{print int($2/1024)}' /proc/$P/status) MB"
awk -F'[ ,]+' '{u+=$1;n++;m=$3} END{print "GPU avg",u/n"%, memory",m,"MB"}' android/out/gpu.$$; rm android/out/gpu.$$
