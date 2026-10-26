#!/bin/sh
# D1116 / D1117: what a co-op stage does on the machine left behind when the
# peer dies mid-stage.
#
# D1116 (branch-authored on feat/coop-chaos, reproduced on the main-line net
# layer by this harness): the drop ran netCoopReset() while the co-op stage was
# still loaded, so netCoopActive() went 0 under a live co-op stage and every
# co-op gate flipped back to its solo form mid-mission. The visible symptom was
# the retail music-state trap in src/game/mp_music.c set_missionstate() -- the
# D1078 fence `if (netCoopActive()) return;` stopped protecting it and an
# unhandled (old,new) pair hit `while(1)`: `kernel heartbeat: no frame rendered
# for 8015 ms`, three dumps with mainThread at the same PC. It fires on the
# STAGE-END / results side of the path, not at the drop itself, so the harness
# shortens the host's own MP time limit (GE_NETGATE_TIME, the D1065 gate
# harness) and lets the host run its own match end with no peer.
#
# D1117: netplayHideSeatView's gate is `s_active && ...`, so the drop un-hid the
# remote seat's viewport and the abandoned machine went split-screen. GE_NETSEATVIEW=1
# (inert unset, logs its own arming) prints every hide->show flip while a stage
# is loaded, which is the observable half of that decision.
#
# The end of the run is driven with GE_NETCOOPENDTEST=<in-stage frame> (the D1091
# host harness that runs the co-op mission end on demand), NOT with
# GE_NETGATE_TIME: measured in this harness, the D1072 H3 rule zeroes g_MpTime and
# g_MpPoint every frame of a live co-op stage (`s_active && netCoopActive()`), so a
# shortened MP limit cannot end a co-op match at all — a stage-34 pair with
# GE_NETGATE_TIME=1500 reached frame 3900 with no STAGE_END and no end-of-match
# flow. That is why the end here is driven explicitly.
#
# Asserts (each printed [ok]/[BAD]; informational lines are marked):
#   both sides exit rc 0 within the deadline (no side had to be killed late)
#   the host kept rendering AFTER the drop (its frame counter moved on)
#   the host ran the co-op mission end after the drop (ENDTEST fired) and reached
#     its co-op report / front end
#   no hang on either side (no `kernel heartbeat`)   -- the D1116 signature
#   no fault (FATAL / EXCEPTION)
#   while the host was still in the co-op stage after the drop, the remote seat's
#     view stayed hidden (no seat-view flip)          -- the D1117 signature
#   informational: whether the co-op orphan latch engaged
#
# Usage: sh tools_pc/netplay_orphan_probe.sh [stage=34] [endframe=1200] [frames=4000]
# Exit: 0 = ORPHAN_PROBE=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
STAGE=${1:-34}; ENDFRAME=${2:-1200}; FRAMES=${3:-4000}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/orphan-probe
mkdir -p "$OUT"
LOGH=$OUT/host.log; LOGC=$OUT/client.log

[ -x "$EXE" ] || { echo "BAD: $EXE missing"; exit 2; }

pidof_ge() { tasklist //FI "IMAGENAME eq ge007.x86_64.exe" //FO CSV //NH |
             awk -F'","' '{gsub(/"/,"",$2); print $2}'; }

taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1

env GE_NETCOOP=$STAGE GE_NETCOOPPROBE=1 GE_NETUI_HOST=1 GE_NETUI_START=$STAGE \
    GE_NETCOOPENDTEST=$ENDFRAME GE_NETSEATVIEW=1 GE_NETTRACE=${TRACE:-60} \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 4
HOSTPID=$(pidof_ge | head -1)
env GE_NETCOOPPROBE=1 GE_NETUI_JOIN=127.0.0.1 GE_NETSEATVIEW=1 GE_NETTRACE=${TRACE:-60} \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGC" 2>&1 &
CP=$!
sleep 14
CLIENTPID=$(pidof_ge | grep -v "^${HOSTPID}$" | head -1)
echo "host pid=${HOSTPID:-?} client pid=${CLIENTPID:-?} (killing the client mid-stage)"
if [ -z "$CLIENTPID" ]; then echo "BAD: could not find the client pid"; exit 2; fi
taskkill //F //PID "$CLIENTPID" >/dev/null 2>&1 || echo "  [BAD] taskkill failed"

deadline=$(( $(date +%s) + FRAMES / 20 + 180 ))
HD=; CD=; HUNG=0
while :; do
    kill -0 "$HP" 2>/dev/null || HD=1
    kill -0 "$CP" 2>/dev/null || CD=1
    [ -n "$HD" ] && [ -n "$CD" ] && break
    if [ "$(date +%s)" -ge "$deadline" ]; then
        echo "TIMEOUT - killing both (the asserts below name what hung)"
        HUNG=1
        kill "$HP" 2>/dev/null || true
        taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
        break
    fi
    sleep 2
done
wait "$HP" && RH=0 || RH=$?
wait "$CP" 2>/dev/null && RC=0 || RC=$?   # the client was killed on purpose
echo "stage=$STAGE endframe=$ENDFRAME frames=$FRAMES HOST_RC=$RH (the client was killed by design)"

OK=1
chk() { # <label> <log> <pattern> <want: "=N" exact, ">=N" at least, "0" none>
    n=$(grep -c "$3" "$2" || true)
    case "$4" in
        0)   [ "$n" = 0 ] && r=ok || r=BAD ;;
        =*)  [ "$n" = "${4#=}" ] && r=ok || r=BAD ;;
        ">="*) [ "$n" -ge "${4#>=}" ] && r=ok || r=BAD ;;
        *)   r=BAD ;;
    esac
    [ "$r" = ok ] || OK=0
    echo "  [$r] $1 (count $n, want $4)"
}
# After the drop line, did the host's frame counter keep moving?
AFTER=$(awk '/session inactive/{seen=1} seen && /frame [0-9]+ rendered/{last=$0} END{print (last==""?"none":last)}' "$LOGH" 2>/dev/null)
if [ "$AFTER" != none ]; then r=ok; else r=BAD; OK=0; fi
echo "  [$r] host kept rendering after the drop (last post-drop render line: ${AFTER:0:60})"
[ "$RH" = 0 ] || { OK=0; echo "  [BAD] the host exited cleanly (rc $RH)"; }
chk "host ran the co-op mission end after the drop" "$LOGH" "harness ENDTEST" ">=1"
chk "host reached its co-op report / front end" "$LOGH" "netcoop: report\|report menu\|back at the front end" ">=1"
POSTCOOP=$(awk '/session inactive/{seen=1} seen && /COOPTICK/{c++} END{print c+0}' "$LOGH" 2>/dev/null)
[ "$POSTCOOP" -ge 1 ] && r=ok || { r=BAD; OK=0; }
echo "  [$r] the co-op clock kept running after the drop (COOPTICK lines post-drop: $POSTCOOP, want >=1)"
chk "no hang on the host (D1116 signature: kernel heartbeat)" "$LOGH" "kernel heartbeat" 0
chk "no hang on the client" "$LOGC" "kernel heartbeat" 0
chk "no fault on the host" "$LOGH" "FATAL\|EXCEPTION" 0
FLIP=$(awk '/session inactive/{seen=1} seen && /SEATVIEW/{c++} END{print c+0}' "$LOGH" 2>/dev/null)
[ "$FLIP" = 0 ] && r=ok || { r=BAD; OK=0; }
echo "  [$r] remote seat view stayed hidden after the drop (flip count $FLIP, want 0)"
echo "  [info] co-op orphan latch: $(grep -c 'co-op gates held\|orphan latch' "$LOGH" || true) line(s) (0 = pre-fix behaviour, gates dropped with the peer)"
echo "  post-drop host notes:"
awk '/session inactive/{seen=1} seen' "$LOGH" | grep -E "netplay:|netcoop:|SEATVIEW|heartbeat" | sed 's/^/    /' | head -8
if [ "$HUNG" = 1 ]; then OK=0; echo "  [BAD] a side had to be killed (the run timed out)"; fi
echo "ORPHAN_PROBE=$OK"
[ "$OK" = 1 ] || exit 1
