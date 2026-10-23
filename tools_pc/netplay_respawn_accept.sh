#!/bin/sh
# D1068 acceptance loopback for co-op death/respawn sync. Same UI start path
# as netplay_ui_accept.sh; GE_NETRESPTEST makes the host script 12 deaths
# (host kills the client seat, the client seat kills the host's player,
# alternating, 6 each way) with an automatic respawn press (A held on a dead
# local seat, both sides) and turns on the RSP-* per-player lines.
# Assertions (per wire id, i.e. the server's seat numbering on both sides):
#   - both processes exit rc 0
#   - the same death and respawn count per wire on both sides, == the script's
#   - the last RSP-STATE line per wire agrees (alive, body ok) on both sides
#   - no RSP-FAIL-* line on either side (an alive player's body is
#     visible/registered, and the client's alive/dead agrees with the record)
# Usage: sh tools_pc/netplay_respawn_accept.sh [frames=9000] [start=400]
# Exit: 0 = RESPAWN_MATCH=1; 1 otherwise.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
FRAMES=${1:-9000}
START=${2:-400}
EXE=build-pc-online/ge007.x86_64.exe
LOGH=data/d1068-resp-host.log
LOGC=data/d1068-resp-client.log

taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1

GE_NETUI_HOST=1 GE_NETUI_START=27 GE_NETRESPTEST=$START GE_NETTRACE=600 \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETUI_JOIN=127.0.0.1 GE_NETRESPTEST=$START GE_NETTRACE=600 \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGC" 2>&1 &
CP=$!

deadline=$(( $(date +%s) + 420 ))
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

OK=1
[ "$RC_H" = 0 ] && [ "$RC_C" = 0 ] || OK=0
for w in 0 1; do
    for side in H C; do
        LOG=$LOGH; [ $side = C ] && LOG=$LOGC
        d=$(grep -c "RSP-DEATH side=$side wire=$w " "$LOG" || true)
        r=$(grep -c "RSP-RESPAWN side=$side wire=$w " "$LOG" || true)
        last=$(grep "RSP-STATE side=$side wire=$w " "$LOG" | tail -1 | sed 's/.*\(dead=[0-9]* \).*\(body=[0-9]* chr=[0-9]* flags=0x[0-9a-f]* room=[-0-9]*\).*/\1\2/')
        echo "wire=$w side=$side deaths=$d respawns=$r last: $last"
        [ "$d" = 6 ] && [ "$r" = 6 ] || OK=0
        eval "LAST_${side}_$w=\"\$last\""
    done
done
[ "$LAST_H_0" = "$LAST_C_0" ] && [ "$LAST_H_1" = "$LAST_C_1" ] || OK=0
case "$LAST_H_0$LAST_H_1$LAST_C_0$LAST_C_1" in *dead=1*) OK=0;; esac
F=$(grep -c "RSP-FAIL" "$LOGH" "$LOGC" | tr '\n' ' ')
echo "FAILS: $F"
grep -h "RSP-FAIL" "$LOGH" "$LOGC" | head -8
case "$F" in *:[1-9]*) OK=0;; esac
if [ "$OK" = 1 ]; then echo "RESPAWN_MATCH=1"; exit 0; fi
echo "RESPAWN_MATCH=0"
exit 1
