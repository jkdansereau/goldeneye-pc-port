#!/bin/sh
# R2 (D1078) acceptance: co-op guard snapshot replication, MACHINE-ONLY checks
# (desync / bytes). Behaviour (reactions, deaths, yelps, client shots doing no
# damage) is checked by eye by the maintainer -- not scripted here.
#
# One 2-process loopback session of Bunker 1 (stage 9), GE_NETDEMO=walk2 (no
# extra steering), GE_NETHASH=10, side-by-side windows. Quit via GE_QUITFRAME.
#
# Asserts: both rc=0; zero NET parse drops; netplay_hashdiff.py
#   --gate players,chrs.discrete exits 0 (lag window: the client renders ~4 host
#   frames behind, so chrs.discrete may match the host's tuple of the previous
#   sample -- see --lag in netplay_hashdiff.py); chrs.pos p99 <= 32 units;
#   NETSNAP-HOST bytes/s logged.
#
# Usage: sh tools_pc/netplay_guards_accept.sh [stage=9] [frames=3600] [difficulty=0]
# Exit: 0 = GUARDS_ACCEPT=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
STAGE=${1:-9}; FRAMES=${2:-3600}; DIFF=${3:-0}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/guards-accept
mkdir -p "$OUT"
LOGH=$OUT/s$STAGE-host.log
LOGC=$OUT/s$STAGE-client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NETCOOP=$STAGE GE_NETCOOPDIFF=$DIFF GE_NETHASH=10 \
    GE_NETUI_HOST=1 GE_NETUI_START=$STAGE GE_NETDEMO=walk2 GE_NETTRACE=60 \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETHASH=10 GE_NETUI_JOIN=127.0.0.1 GE_NETDEMO=walk2 GE_NETTRACE=60 \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES "$EXE" > "$LOGC" 2>&1 &
CP=$!
deadline=$(( $(date +%s) + 240 ))
HD=; CD=
while :; do
    kill -0 "$HP" 2>/dev/null || HD=1
    kill -0 "$CP" 2>/dev/null || CD=1
    [ -n "$HD" ] && [ -n "$CD" ] && break
    if [ "$(date +%s)" -ge "$deadline" ]; then
        echo "TIMEOUT - killing both"; taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true; break
    fi
    sleep 2
done
wait "$HP" && RH=0 || RH=$?
wait "$CP" && RC=0 || RC=$?
echo "stage=$STAGE diff=$DIFF HOST_RC=$RH CLIENT_RC=$RC"
OK=1
[ "$RH" = 0 ] && [ "$RC" = 0 ] || OK=0
for side in host client; do
    f=$LOGH; [ $side = client ] && f=$LOGC
    n=$(grep 'NET: dropping' "$f" | grep -vc 'dropping tile ordinal' || true)
    if [ "$n" = 0 ]; then r=ok; else r=BAD; OK=0; fi
    echo "  [$r] $side: zero NET parse drops (count $n, want 0)"
done
echo "--- snapshot bytes ---"
grep 'NETSNAP-HOST' "$LOGH" | tail -3 || true
grep 'NETSNAP-CLI' "$LOGC" | tail -2 || true
n=$(grep -c 'NETSNAP-HOST' "$LOGH" || true)
if [ "$n" -ge 1 ]; then r=ok; else r=BAD; OK=0; fi
echo "  [$r] NETSNAP-HOST bytes/s lines logged (count $n, want >= 1)"
echo "--- hashdiff (gate: players,chrs.discrete; lag window 1) ---"
HD_OUT=$(python -I tools_pc/netplay_hashdiff.py "$LOGH" "$LOGC" --gate players,chrs.discrete --lag 1) && HD_RC=0 || HD_RC=$?
echo "$HD_OUT"
[ "$HD_RC" = 0 ] || OK=0
P99=$(echo "$HD_OUT" | sed -n 's/.*chrs.pos.p99=\([0-9.]*\).*/\1/p')
if [ -n "$P99" ] && python -I -c "import sys; sys.exit(0 if float('$P99') <= 32.0 else 1)"; then r=ok; else r=BAD; OK=0; fi
echo "  [$r] chrs.pos p99 <= 32 units (p99=$P99)"
if [ "$OK" = 1 ]; then echo "GUARDS_ACCEPT=1"; exit 0; fi
echo "GUARDS_ACCEPT=0"; exit 1
