#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The acceptance runs of issue #500 on the tablet, as root: device.sh life|kill|bench Image root.img [runs]
# The guest prints ERHAI_SHELL once its shell on hvc0 reads commands. Logs go to a new directory of the current one.
set -eu
mode=$1 image=$2 disk=$3 runs=${4:-20}
case $mode in life | kill | bench) ;; *) echo "device.sh: $mode?"; exit 2 ;; esac
here=$(cd "$(dirname "$0")" && pwd)
out=$mode.$(date +%H%M%S)
mkdir "$out"

# Free pages and the file cache, which the system gives up without writing: a guest's memory pushes cache out, and that comes back.
available() { vm_stat | awk 'NR == 1 {page = $8} /Pages free|File-backed/ {n += $NF} END {printf "%.1f", n * page / 1048576}'; }
wired() { vm_stat | awk 'NR == 1 {page = $8} /Pages wired/ {printf "%.1f", $NF * page / 1048576}'; }
start() {   # name
    rm -f in
    mkfifo in
    "$here/erhai-virt" -r -a "init=/init random.trust_cpu=on panic=-1" "$image" "$disk" <in >"$out/$1.log" 2>"$out/$1.err" &
    pid=$!
    exec 3>in
    for ((i = 0; i < 300; ++i)); do
        grep -q ERHAI_SHELL "$out/$1.log" && return
        kill -0 $pid 2>/dev/null || break
        sleep 0.1
    done
    echo "$1: no shell"
    tail -3 "$out/$1.err" "$out/$1.log"
    kill $pid 2>/dev/null || true
    exit 1
}
finish() {   # name
    local status=0
    wait $pid || status=$?
    exec 3>&-
    [ $status = 0 ] && grep -q ERHAI_RESULT_5050 "$out/$1.log" || { echo "$1: status $status"; tail -3 "$out/$1.err"; exit 1; }
}
proof='echo ERHAI_RESULT_$((100*101/2)); sync; poweroff -f'

echo "available $(available) wired $(wired)"
for ((run = 1; run <= runs; ++run)); do
    before=$(available) wired=$(wired)
    case $mode in
    life)
        start "$run"
        echo "$proof" >&3
        finish "$run" ;;
    kill)
        start "$run"
        echo 'sysbench cpu --threads=4 --time=60 run' >&3
        sleep 1
        kill -KILL $pid
        wait $pid 2>/dev/null || true
        exec 3>&-
        start "$run-after"
        echo "$proof" >&3
        finish "$run-after" ;;
    bench)
        start "$run"
        cat "$here/benchmark.cmd" >&3
        finish "$run"
        grep -E 'events per second|IOPS' "$out/$run.log" ;;
    esac
    sleep 0.5
    echo "$mode $run: available $before -> $(available) MiB, wired $wired -> $(wired) MiB"
done
