#!/bin/sh
# D1166: F4 runtime evidence for the D1164 front-end launch debounce.
#
# D1164 F4: netplayClientOnStageStart treats any STAGE_START whose syncid this
# side has not seen as "not a beacon", and its front-end branch called
# netplayLaunchMpStage() unconditionally — a fresh syncid per packet was a launch
# request per packet, and it was the one follow path with no latch (the in-stage
# path latches via s_followPending). The gate that landed: one launch request per
# second, logged when suppressed.
#
# This run drives it on the wire: the host re-announces the stage it is already in
# several times with a FRESH syncid each time (GE_NETSTAGESTORM, the D1166
# test-only knob in npHostStageSync, inert when unset), ~0.25 s apart, while the
# client is still at its front end. The client must launch exactly once and
# converge into the stage anyway.
#
# Asserts (each printed [ok]/[BAD]):
#   both processes exit rc 0 (GE_QUITFRAME only)
#   the host fired the storm (NETSTORM announce lines >= 2)
#   the client's launches stayed at ONE PER SECOND or slower (launch lines <= 2
#     for an 8-packet storm spread over ~2 s; the gate is a RATE cap, not
#     idempotence — see the residual note in the findings entry)
#   the client logged at least one suppressed launch ("within 1 s of the one
#     already taken; ignored")
#   the debounce did not break the follow: the client is in the stage (its own
#     NETTRACE side=C lines exist) and both sides agree on the stage
#   no fault: no FATAL / EXCEPTION on either side
#
# Usage: sh tools_pc/netplay_f4_launchstorm_probe.sh [stage=9] [frames=1500] [storm=8]
# Exit: 0 = F4_PROBE=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
STAGE=${1:-9}; FRAMES=${2:-1500}; STORM=${3:-8}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/f4-probe
mkdir -p "$OUT"
LOGH=$OUT/host.log; LOGC=$OUT/client.log

[ -x "$EXE" ] || { echo "BAD: $EXE missing"; exit 2; }

taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1

env GE_NETCOOP=$STAGE GE_NETCOOPPROBE=1 GE_NETSTAGESTORM=$STORM \
    GE_NETUI_HOST=1 GE_NETUI_START=$STAGE GE_NETTRACE=${TRACE:-60} \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
env GE_NETCOOPPROBE=1 GE_NETUI_JOIN=127.0.0.1 GE_NETTRACE=${TRACE:-60} \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGC" 2>&1 &
CP=$!

deadline=$(( $(date +%s) + 300 ))
HD=; CD=
while :; do
    kill -0 "$HP" 2>/dev/null || HD=1
    kill -0 "$CP" 2>/dev/null || CD=1
    [ -n "$HD" ] && [ -n "$CD" ] && break
    if [ "$(date +%s)" -ge "$deadline" ]; then
        # A hung side must not wedge the harness: break out AND kill, then the
        # waits below return. (D1166 measured a client that stopped rendering; the
        # first version of this script broke out of the loop but still waited.)
        echo "TIMEOUT - killing both (report this run)"
        kill "$HP" "$CP" 2>/dev/null
        taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1
        break
    fi
    sleep 2
done
wait "$HP" && RH=0 || RH=$?
wait "$CP" && RC=0 || RC=$?
echo "stage=$STAGE storm=$STORM HOST_RC=$RH CLIENT_RC=$RC"

OK=1
chk() { # <label> <log> <pattern> <want: exact count or "1"/"0" markers>
    # $4 = "=" for exact count, ">=" for at least one, "0" for none
    n=$(grep -c "$3" "$2" || true)
    case "$4" in
        0)  [ "$n" = 0 ] && r=ok || r=BAD ;;
        =*) [ "$n" = "${4#=}" ] && r=ok || r=BAD ;;
        "<=2") [ "$n" -le "${4#<=}" ] && r=ok || r=BAD ;;
        *)  [ "$n" -ge "${4#>=}" ] && r=ok || r=BAD ;;
    esac
    [ "$r" = ok ] || OK=0
    echo "  [$r] $1 (count $n, want $4)"
}
[ "$RH" = 0 ] && [ "$RC" = 0 ] || { OK=0; echo "  [BAD] both processes exited cleanly"; }
chk "host fired the fresh-syncid storm" "$LOGH" "NETSTORM: announced stage $STAGE again" ">1"
chk "client took exactly ONE launch despite the storm" "$LOGC" \
    "the host started stage $STAGE" "=1"
chk "client suppressed at least one launch request (1 s window)" "$LOGC" \
    "within 1 s of the one already taken; ignored" ">=1"
chk "follow still worked: client is in the stage" "$LOGC" "NETTRACE side=C" ">=1"
chk "host still in the stage" "$LOGH" "NETTRACE side=H" ">=1"
chk "no fault on the host" "$LOGH" "FATAL\|EXCEPTION" 0
chk "no fault on the client" "$LOGC" "FATAL\|EXCEPTION" 0
echo "  host storm announces:"
grep "NETSTORM: announced" "$LOGH" | sed 's/^/    /' | head -4
echo "  client suppressed launches:"
grep "within 1 s of the one already taken" "$LOGC" | sed 's/^/    /' | head -4

echo "F4_PROBE=$OK"
[ "$OK" = 1 ] || exit 1
