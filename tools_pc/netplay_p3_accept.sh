#!/bin/sh
# D1064 (P3) acceptance loopback — 2P stage 27, host + client in one
# process tree, both seats driven by the GE_NETDEMO script, the host's
# MP time limit shortened to 900 frames (GE_NETGATE_TIME) so the
# game's own timeout end (mpCalculateAwards -> g_gameOverFlag) falls
# inside the run. Both exit via GE_QUITFRAME=2400 (~40s).
#
# Usage: sh tools_pc/netplay_p3_accept.sh   (from anywhere; cds to the repo root)
# Exit: 0 = both processes exited 0; 1 = timeout or nonzero rc.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
EXE=build-pc-online/ge007.x86_64.exe
LOGH=data/d1064-p3a-host.log
LOGC=data/d1064-p3a-client.log

# a stale ge007 from a previous attempt would hold port 27101 and the
# log files — clear the field first
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1

GE_NET_HOST=1 GE_NETDEMO=1 GE_FORCE2P=1 GE_NETGATE_TIME=900 \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=2400 \
    "$EXE" -level_27 > "$LOGH" 2>&1 &
HP=$!
sleep 4
GE_NET_JOIN=127.0.0.1 GE_NETDEMO=1 GE_FORCE2P=1 \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=2400 \
    "$EXE" -level_27 > "$LOGC" 2>&1 &
CP=$!

deadline=$(( $(date +%s) + 150 ))
while :; do
    kill -0 "$HP" 2>/dev/null || HP_DONE=1
    kill -0 "$CP" 2>/dev/null || CP_DONE=1
    [ -n "$HP_DONE" ] && [ -n "$CP_DONE" ] && break
    if [ "$(date +%s)" -ge "$deadline" ]; then
        echo "TIMEOUT — killing both"
        taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
        exit 1
    fi
    sleep 2
done
wait "$HP" && RC_H=0 || RC_H=$?
wait "$CP" && RC_C=0 || RC_C=$?
echo "CLIENT_RC=$RC_C HOST_RC=$RC_H"
if [ "$RC_H" = 0 ] && [ "$RC_C" = 0 ]; then
    exit 0
fi
exit 1
