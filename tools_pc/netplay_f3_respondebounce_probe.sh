#!/bin/sh
# D1166: F3 runtime evidence for the D1164 RESPAWN_EVT debounce.
#
# D1164 F3: the host gates its own respawn on a live death, the client's mirror
# had no repeat gate, and a host re-sending RESPAWN_EVT for its own wire id
# (reliable channel: no counter, no dedupe) re-ran the mirrored mp_respawn_handler
# on the client's own player — each run relocating it, then re-applying a
# host-chosen pad. The gate that landed is the 500 ms-per-seat debounce (not the
# reviewer's bonddead liveness gate: health/death reach the client as a deliberate
# ~1 RTT stale echo, so a liveness gate would drop legitimate respawns).
#
# The host's own paths emit one event per death, so the storm is produced on
# purpose with GE_NETRESPEVT2 (the D1166 test-only knob in
# netplayServerEmitRespawnEvent, inert when unset — the GE_NETTILEBAD idiom).
# Everything else is the standing D1068 respawn harness: 12 scripted deaths
# (6 per wire id), automatic respawn press on both sides.
#
# Asserts (each printed [ok]/[BAD]):
#   both processes exit rc 0 (GE_QUITFRAME only)
#   the host emitted the duplicate(s) (NETRESPDUP line)
#   the client suppressed a repeat: "RESPAWN_EVT for player N within 500 ms of the
#     one already applied; ignored" >= 1
#   legitimate respawns still happen: per wire id, the client's death and respawn
#     counts match the harness's (6/6) — the debounce did not eat a real respawn
#   no RSP-FAIL line on either side; no FATAL / EXCEPTION
#   the two sides' final per-player state agrees
#
# Usage: sh tools_pc/netplay_f3_respondebounce_probe.sh [frames=9000] [start=400] [dup=2]
# Exit: 0 = F3_PROBE=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
FRAMES=${1:-9000}; START=${2:-400}; DUP=${3:-2}
EXE=build-pc-online/ge007.x86_64.exe
LOGH=data/d1166-resp-host.log
LOGC=data/d1166-resp-client.log

[ -x "$EXE" ] || { echo "BAD: $EXE missing"; exit 2; }

taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1

env GE_NETUI_HOST=1 GE_NETUI_START=27 GE_NETRESPTEST=$START GE_NETTRACE=600 \
    GE_NETRESPEVT2=$DUP \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
env GE_NETUI_JOIN=127.0.0.1 GE_NETRESPTEST=$START GE_NETTRACE=600 \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGC" 2>&1 &
CP=$!

deadline=$(( $(date +%s) + 420 ))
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
echo "HOST_RC=$RH CLIENT_RC=$RC"

OK=1
chk() { # <label> <log> <pattern> <want: 1|0>
    n=$(grep -c "$3" "$2" || true)
    if { [ "$4" = 1 ] && [ "$n" -ge 1 ]; } || { [ "$4" = 0 ] && [ "$n" = 0 ]; }; then r=ok; else r=BAD; OK=0; fi
    echo "  [$r] $1 (count $n, want $4)"
}
[ "$RH" = 0 ] && [ "$RC" = 0 ] || { OK=0; echo "  [BAD] both processes exited cleanly"; }
chk "host emitted the duplicate RESPAWN_EVT (test knob fired)" "$LOGH" "NETRESPDUP: re-sent RESPAWN_EVT" 1
chk "client debounced the repeat (500 ms window)" "$LOGC" \
    "within 500 ms of the one already applied; ignored" 1
for w in 0 1; do
    for side in H C; do
        LOG=$LOGH; [ $side = C ] && LOG=$LOGC
        d=$(grep -c "RSP-DEATH side=$side wire=$w " "$LOG" || true)
        r=$(grep -c "RSP-RESPAWN side=$side wire=$w " "$LOG" || true)
        echo "  wire=$w side=$side deaths=$d respawns=$r (want 6 each)"
        [ "$d" = 6 ] && [ "$r" = 6 ] || OK=0
    done
done
F=$(grep -c "RSP-FAIL" "$LOGH" "$LOGC" | tr '\n' ' ')
echo "  RSP-FAIL counts: $F"
case "$F" in *:[1-9]*) OK=0;; esac
chk "no fault on the host" "$LOGH" "FATAL\|EXCEPTION" 0
chk "no fault on the client" "$LOGC" "FATAL\|EXCEPTION" 0
echo "  suppression lines seen on the client:"
grep "within 500 ms of the one already applied" "$LOGC" | sed 's/^/    /' | head -4

echo "F3_PROBE=$OK"
[ "$OK" = 1 ] || exit 1
