#!/bin/sh
# D1166: F2 runtime evidence for the D1164 destroyed-object level clamp.
#
# The claim D1164 F2 could not get runtime proof for: netObjClientApply passed the
# wire destruction level to objDeform with only "> 0" as the bound, objDeform
# indexes a six-entry seed table (Seed[6] / seed[6], and at [explosiontype + 3]),
# and an HONEST host reaches the out-of-table values on its own
# (objGetDestroyedLevel = ((s32)maxdamage >> 2) + 1, so maxdamage >= 20 gives
# level >= 6 and maxdamage >= 60 gives level >= 16 > the enum's 15).
#
# This run drives the wire case: the host kills setup object <ord> through the
# game's own damage path (GE_NETOBJTEST, D1084) and reports the doctored level
# GE_NETOBJTESTLEVEL (the D1166 test-only knob in netobj.c, inert when unset).
# The client must clamp it before objDeform, deform with the in-bounds
# substitute, and finish the run without a fault.
#
# Asserts (each printed [ok]/[BAD]):
#   both processes exit rc 0 (GE_QUITFRAME only)
#   the host armed the knob (its warning line is present)
#   the client logged the clamp: "destroyed level <N> is outside the deformation
#     seed table (want < 16); deforming with 15 instead" (E_EXPLOSIONTYPE_COUNT is 16,
#     so the in-bounds substitute is 15 -- not 14 as D1164's prose said)
#   the client still mirrored the destruction (the obj <ord> -> destroyed line
#     exists, and the clamp line references the same object transition)
#   no fault: no FATAL / EXCEPTION line on either side
#   the honest path is unchanged: with GE_NETOBJTESTLEVEL unset the clamp line
#     never appears (checked as a second, short control run unless NOCTRL=1)
#
# Usage: sh tools_pc/netplay_f2_deform_probe.sh [stage=22] [ord=8] [frames=1200]
#        [killframe=300] [level=200]
# Exit: 0 = F2_PROBE=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
STAGE=${1:-22}; ORD=${2:-8}; FRAMES=${3:-1200}; KILLF=${4:-300}; LEVEL=${5:-200}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/f2-probe
mkdir -p "$OUT"

[ -x "$EXE" ] || { echo "BAD: $EXE missing"; exit 2; }

run_pair() { # <tag> <extra-host-env-assignment or empty>
    tag=$1; extra=$2
    LOGH=$OUT/$tag-host.log; LOGC=$OUT/$tag-client.log
    taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
    sleep 1
    env GE_NETCOOP=$STAGE GE_NETCOOPPROBE=1 GE_NETOBJTEST=K$ORD@$KILLF \
        GE_NETUI_HOST=1 GE_NETUI_START=$STAGE $extra \
        GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES \
        "$EXE" > "$LOGH" 2>&1 &
    HP=$!
    sleep 3
    env GE_NETCOOPPROBE=1 \
        GE_NETUI_JOIN=127.0.0.1 \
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
            echo "TIMEOUT - killing both (report this run)"; break
        fi
        sleep 2
    done
    wait "$HP" && RH=0 || RH=$?
    wait "$CP" && RC=0 || RC=$?
    echo "$tag: HOST_RC=$RH CLIENT_RC=$RC"
}

OK=1
chk() { # <label> <log> <pattern> <want: 1|0>
    n=$(grep -c "$3" "$2" || true)
    if { [ "$4" = 1 ] && [ "$n" -ge 1 ]; } || { [ "$4" = 0 ] && [ "$n" = 0 ]; }; then r=ok; else r=BAD; OK=0; fi
    echo "  [$r] $1 (count $n, want $4)"
}

run_pair doctored "GE_NETOBJTESTLEVEL=$LEVEL"
[ "$RH" = 0 ] && [ "$RC" = 0 ] || { OK=0; echo "  [BAD] both processes exited cleanly"; }
chk "host armed the test-only level override" "$LOGH" "GE_NETOBJTESTLEVEL=$LEVEL armed" 1
chk "host killed the object via the game's damage path" "$LOGH" "NETOBJ: OBJKILL side=H" 1
chk "client clamped the level before objDeform" "$LOGC" \
    "outside the deformation seed table (want < 16); deforming with 15 instead" 1
chk "clamp names the doctored level" "$LOGC" "destroyed level $LEVEL is outside" 1
chk "client still mirrored the destruction (transition logged)" "$LOGC" \
    "NETOBJ-CLIENT: obj $ORD -> destroyed" 1
chk "no fault on the host" "$LOGH" "FATAL\|EXCEPTION" 0
chk "no fault on the client" "$LOGC" "FATAL\|EXCEPTION" 0

if [ "${NOCTRL:-0}" != 1 ]; then
    run_pair control ""
    [ "$RH" = 0 ] && [ "$RC" = 0 ] || { OK=0; echo "  [BAD] control run exited cleanly"; }
    chk "control: no level override armed" "$LOGH" "GE_NETOBJTESTLEVEL" 0
    chk "control: no clamp line (honest path unchanged)" "$LOGC" \
        "outside the deformation seed table" 0
    chk "control: object still destroyed on the client" "$LOGC" \
        "NETOBJ-CLIENT: obj $ORD -> destroyed" 1
fi

echo "F2_PROBE=$OK"
[ "$OK" = 1 ] || exit 1
