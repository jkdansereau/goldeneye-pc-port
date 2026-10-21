#!/bin/sh
# D1067 acceptance loopback for the UI start path + score sync. No -level_NN,
# no GE_NET_HOST/JOIN, no GE_FORCE2P: both processes boot to the front end
# and the GE_NETUI_* harness (port/src/net/netmenu.c) calls the SAME
# netplayStartHost / netplayStartJoin the Online page's Host / Join rows
# call; the host then launches MP stage 27 through the front end's own
# start path and the client follows on STAGE_START. GE_NETKILLTEST makes the
# host's player kill the remote seat once through the game's own
# record_damage_kills; the host's NET-SCORES SENT line must equal the
# client's NET-SCORES APPLIED line (server seat numbering on both).
#
# Usage: sh tools_pc/netplay_ui_accept.sh [frames=2400]
# Exit: 0 = both rc 0 and the score lines match; 1 otherwise.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
FRAMES=${1:-2400}
EXE=build-pc-online/ge007.x86_64.exe
LOGH=data/d1067-ui-host.log
LOGC=data/d1067-ui-client.log

taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1

GE_NETUI_HOST=1 GE_NETUI_START=27 GE_NETKILLTEST=300 \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETUI_JOIN=127.0.0.1 \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGC" 2>&1 &
CP=$!

deadline=$(( $(date +%s) + 180 ))
while :; do
    kill -0 "$HP" 2>/dev/null || HP_DONE=1
    kill -0 "$CP" 2>/dev/null || CP_DONE=1
    [ -n "$HP_DONE" ] && [ -n "$CP_DONE" ] && break
    if [ "$(date +%s)" -ge "$deadline" ]; then
        echo "TIMEOUT - killing both"
        taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
        exit 1
    fi
    sleep 2
done
wait "$HP" && RC_H=0 || RC_H=$?
wait "$CP" && RC_C=0 || RC_C=$?
echo "CLIENT_RC=$RC_C HOST_RC=$RC_H"
SENT=$(grep "NET-SCORES SENT" "$LOGH" | tail -1 | sed 's/.*NET-SCORES SENT: //')
APPL=$(grep "NET-SCORES APPLIED" "$LOGC" | tail -1 | sed 's/.*NET-SCORES APPLIED: //')
echo "HOST   SENT:    $SENT"
echo "CLIENT APPLIED: $APPL"
if [ -n "$SENT" ] && [ "$SENT" = "$APPL" ] && [ "$RC_H" = 0 ] && [ "$RC_C" = 0 ]; then
    echo "SCORES_MATCH=1"
    exit 0
fi
echo "SCORES_MATCH=0"
exit 1
