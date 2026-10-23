#!/bin/sh
# Co-op divergence test: stage 27 loopback, GE_NETDEMO=${DEMO:-walk} (the client walks
# continuously with periodic turns, the host stands), GE_NETTRACE on both
# sides, then the trace join. Usage:
#   sh tools_pc/netplay_walk.sh [auth=1|0] [frames=3600] [trace_every=10]
# Logs: data/netwalk-auth<A>-{host,client}.log ; join printed at the end.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
AUTH=${1:-1}; FRAMES=${2:-3600}; EVERY=${3:-10}
EXE=build-pc-online/ge007.x86_64.exe
LOGH=data/netwalk-auth$AUTH-host.log
LOGC=data/netwalk-auth$AUTH-client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NET_HOST=1 GE_NETDEMO=${DEMO:-walk} GE_FORCE2P=1 GE_NETAUTH=$AUTH GE_NETTRACE=$EVERY \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES "$EXE" -level_27 > "$LOGH" 2>&1 &
HP=$!
sleep 4
GE_NET_JOIN=127.0.0.1 GE_NETDEMO=${DEMO:-walk} GE_FORCE2P=1 GE_NETAUTH=$AUTH GE_NETTRACE=$EVERY \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES "$EXE" -level_27 > "$LOGC" 2>&1 &
CP=$!
deadline=$(( $(date +%s) + 240 ))
while kill -0 "$HP" 2>/dev/null || kill -0 "$CP" 2>/dev/null; do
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
python tools_pc/netplay_trace_join.py "$LOGH" "$LOGC"
