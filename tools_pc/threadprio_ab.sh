#!/usr/bin/env bash
# threadprio_ab.sh -- P12: measure whether GE_THREADPRIO=1 (D959/D961) actually
# helps under CPU load. Runs the same scripted level twice per condition with a
# fixed number of busy-loop processes saturating cores, then prints the cadence
# windows and the SLOW-frame counts side by side.
#
#   tools_pc/threadprio_ab.sh [--exe PATH] [--level dam] [--secs 30] [--load 3]
#
# Read the numbers from the "steady" window (the last cadence line per run):
# the bucket of sub-7 ms present gaps is the one that moves with thread priority;
# tick and dropped-slot counts do not. Repeat on Deck/macOS before concluding -
# on Linux the raise needs RLIMIT_NICE and usually logs "not permitted".
set -u
cd "$(dirname "$0")/.."
EXE=build-pc/ge007.x86_64.exe; LEVEL=dam; SECS=30; LOAD=3; OUT=scratch/p12
while [ $# -gt 0 ]; do
    case "$1" in
        --exe) EXE=$2; shift 2;;
        --level) LEVEL=$2; shift 2;;
        --secs) SECS=$2; shift 2;;
        --load) LOAD=$2; shift 2;;
        --out) OUT=$2; shift 2;;
        *) echo "unknown option $1" >&2; exit 2;;
    esac
done
[ -f "$EXE" ] || { echo "error: $EXE not built" >&2; exit 2; }
mkdir -p "$OUT"
PIDS=()
cleanup() { for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null; done; PIDS=(); }
trap cleanup EXIT

run() { # label prio
    for rep in 1 2; do
        PIDS=()
        for i in $(seq 1 "$LOAD"); do (while :; do :; done) & PIDS+=($!); done
        GE_THREADPRIO=$2 timeout -k 5 $((SECS + 60)) bash tools_pc/levelbench.sh \
            --exe "$EXE" --secs "$SECS" --out "$OUT/${1}-rep${rep}" "$LEVEL" \
            > "$OUT/${1}-rep${rep}.log" 2>&1
        rc=$?
        cleanup
        echo "=== $1 rep$rep (GE_THREADPRIO=$2) rc=$rc"
        grep -a "cadence:" "$OUT/${1}-rep${rep}/ge007.log" 2>/dev/null | tail -1
        echo "slow-frame lines: $(grep -ac 'SLOW frame' "$OUT/${1}-rep${rep}.log" 2>/dev/null)"
    done
}

run noprio 0
run threadprio 1
