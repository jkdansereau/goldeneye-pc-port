#!/bin/sh
# D1070 co-op all-stage matrix. For EVERY MP stage in the port's MP stage
# table (12 vanilla + the Game.CutContent stages Statue/Cradle -- the ini must
# have CutContent = 1), run ONE short UI-started 2P loopback session (host
# launches the stage through the front end's own start path, the client
# follows on STAGE_START; GE_NETDEMO=walk2 walks both seats), strictly
# sequential, and print one line per stage plus ALLSTAGES_PASS=1|0.
# Usage: sh tools_pc/netplay_allstages.sh [frames=2400] ["id:Name id:Name ..."]
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
FRAMES=${1:-2400}
STAGES=${2:-"38:Temple 31:Complex 50:Caves 48:Library 45:Basement 46:Stack 34:Facility 27:Bunker2 24:Archives 39:Caverns 32:Egypt 22:Statue 41:Cradle"}
EXE=build-pc-online/ge007.x86_64.exe
ALL=1
OUT=data/allstages
mkdir -p "$OUT"
for sn in $STAGES; do
    ID=${sn%%:*}; NAME=${sn#*:}
    LH=$OUT/s$ID-host.log; LC=$OUT/s$ID-client.log
    taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
    sleep 1
    GE_NETUI_HOST=1 GE_NETUI_START=$ID GE_NETDEMO=walk2 GE_NETVISWARP=1 GE_NETTRACE=60 \
        GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES "$EXE" > "$LH" 2>&1 &
    HP=$!
    sleep 3
    GE_NETUI_JOIN=127.0.0.1 GE_NETDEMO=walk2 GE_NETVISWARP=1 GE_NETTRACE=60 \
        GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES "$EXE" > "$LC" 2>&1 &
    CP=$!
    deadline=$(( $(date +%s) + 150 ))
    HD=; CD=
    while :; do
        kill -0 "$HP" 2>/dev/null || HD=1
        kill -0 "$CP" 2>/dev/null || CD=1
        [ -n "$HD" ] && [ -n "$CD" ] && break
        if [ "$(date +%s)" -ge "$deadline" ]; then
            taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
            break
        fi
        sleep 2
    done
    wait "$HP" && RH=0 || RH=$?
    wait "$CP" && RC=0 || RC=$?
    python tools_pc/netplay_stage_eval.py "$ID" "$NAME" "$LH" "$LC" "$RH" "$RC" || ALL=0
done
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
echo "ALLSTAGES_PASS=$ALL"
[ "$ALL" = 1 ]
