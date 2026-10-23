#!/bin/sh
# D1070 acceptance for the co-op match-end flow. UI-started stage (default 27),
# GE_NETENDTEST=<stage frame> on both sides: the actor opens its pause menu on
# the Exit-confirm "yes" state and presses A (the game's own Exit ->
# mpCalculateAwards branch), then both sides auto-press A on the results screen.
#   who=host   : the host ends. Asserts: STAGE_END broadcast; the client logs
#                "entering the game's end-of-match flow"; both log NET-RESULTS
#                (same stage) and then NET-MENU (back at the front end,
#                results shown); both rc 0.
#   who=client : the client quits. Asserts: the client logs NET-CLIENT-QUIT, the
#                host logs "the client left" and has NO NET-MENU/NET-RESULTS
#                (it keeps playing to GE_QUITFRAME), the client logs NET-RESULTS
#                then NET-MENU; both rc 0.
# Usage: sh tools_pc/netplay_end_accept.sh [who=host|client] [frames=3600] [stage=27]
# Exit: 0 = END_FLOW_MATCH=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
WHO=${1:-host}; FRAMES=${2:-3600}; STAGE=${3:-27}
EXE=build-pc-online/ge007.x86_64.exe
LOGH=data/d1070-end-$WHO-host.log
LOGC=data/d1070-end-$WHO-client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NETUI_HOST=1 GE_NETUI_START=$STAGE GE_NETDEMO=walk2 GE_NETENDTEST=400 GE_NETENDWHO=$WHO GE_NETTRACE=60 \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETUI_JOIN=127.0.0.1 GE_NETDEMO=walk2 GE_NETENDTEST=400 GE_NETENDWHO=$WHO GE_NETTRACE=60 \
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
echo "who=$WHO CLIENT_RC=$RC HOST_RC=$RH"
OK=1
[ "$RH" = 0 ] && [ "$RC" = 0 ] || OK=0
chk() { # <label> <log> <pattern> <want: 1|0>
    n=$(grep -c "$3" "$2" || true)
    if { [ "$4" = 1 ] && [ "$n" -ge 1 ]; } || { [ "$4" = 0 ] && [ "$n" = 0 ]; }; then r=ok; else r=BAD; OK=0; fi
    echo "  [$r] $1 (count $n, want $4)"
}
if [ "$WHO" = host ]; then
    chk "host broadcast STAGE_END" "$LOGH" "STAGE_END broadcast" 1
    chk "client entered the end-of-match flow" "$LOGC" "entering the game's end-of-match flow" 1
    chk "host NET-RESULTS" "$LOGH" "NET-RESULTS side=H" 1
    chk "client NET-RESULTS" "$LOGC" "NET-RESULTS side=C" 1
    chk "host NET-MENU (results shown)" "$LOGH" "NET-MENU side=H .*results shown" 1
    chk "client NET-MENU (results shown)" "$LOGC" "NET-MENU side=C .*results shown" 1
    chk "client did not drop straight to title" "$LOGC" "returning to title" 0
else
    chk "client NET-CLIENT-QUIT" "$LOGC" "NET-CLIENT-QUIT" 1
    chk "host saw the client leave" "$LOGH" "session inactive (the client left)" 1
    chk "host kept playing (no NET-RESULTS)" "$LOGH" "NET-RESULTS side=H" 0
    chk "client NET-RESULTS" "$LOGC" "NET-RESULTS side=C" 1
    chk "client NET-MENU (results shown)" "$LOGC" "NET-MENU side=C .*results shown" 1
fi
grep -h "NET-RESULTS\|NET-MENU\|NET-CLIENT-QUIT\|NET-ENDTEST" "$LOGH" "$LOGC" | cut -c1-170
if [ "$OK" = 1 ]; then echo "END_FLOW_MATCH=1"; exit 0; fi
echo "END_FLOW_MATCH=0"; exit 1
