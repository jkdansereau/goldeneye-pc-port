#!/bin/sh
# D1166: F1 runtime evidence for the D1164 session-authority gate.
#
# Three peers, one host: a host + an accepted client mid-stage (the normal
# two-process loopback), plus a THIRD ENet-speaking peer (tools_pc/netplay_probepeer.c)
# that never performs the CONNECT / ROM-identity handshake and pushes
# valid-magic MOVE / DOOR_USE / RESPAWN_REQ / NAME anyway.
#
# Asserts (each printed [ok]/[BAD]):
#   both game processes exit rc 0 (GE_QUITFRAME only — never killed)
#   the host logs a session drop for kind 6 (MOVE) and for kind 17 (DOOR_USE)
#   the hostile NAME never lands: no "PEEROUTSIDESESSION" string in the host log,
#     while the legitimate client's name line is still present (the gate did not
#     break the honest path)
#   the hostile MOVEs are not applied: the host's applied-move counter
#     (NETTRACE moverx=) grows no faster than the in-stage frame counter over the
#     probe window (an accepted client sends at most one MOVE per frame; the probe
#     sends COUNT packets in that same window)
#   the door handler never ran for the hostile peer: zero "NETDOOR: DOOR_USE"
#     lines on the host (no demo press is armed in this run, so any handler line
#     would be the hostile peer's)
#
# Usage: sh tools_pc/netplay_f1_probe.sh [stage=9] [frames=3000]
#        [probe-count=200] [probe-interval-ms=15]
# Exit: 0 = F1_PROBE=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
STAGE=${1:-9}; FRAMES=${2:-3000}; PCOUNT=${3:-200}; PINTERVAL=${4:-15}
EXE=build-pc-online/ge007.x86_64.exe
LIB=build-pc-online/libenet.a
PROBE_SRC=tools_pc/netplay_probepeer.c
PROBE_EXE=build-pc-online/netplay_probepeer.exe
OUT=data/f1-probe
mkdir -p "$OUT"
LOGH=$OUT/host.log; LOGC=$OUT/client.log; LOGP=$OUT/probe.log

[ -x "$EXE" ] || { echo "BAD: $EXE missing (configure -DGE_ONLINE=ON and build build-pc-online)"; exit 2; }
[ -f "$LIB" ] || { echo "BAD: $LIB missing (the GE_ONLINE build produces it)"; exit 2; }

# The probe must speak the CURRENT wire version: take the magic from the header,
# never from a copy baked into the tool. A stale magic would be dropped by the
# PARSER and would look like the session gate having worked.
VBYTE=$(awk '/^#define NET_MAGIC/ { if (match($0, /x[0-9a-fA-F][0-9a-fA-F]/)) print substr($0, RSTART+1, 2) }' port/include/net/net.h)
case "$VBYTE" in
    [0-9a-fA-F][0-9a-fA-F]) ;;
    *) echo "BAD: could not read the NET_MAGIC version byte from port/include/net/net.h"; exit 2 ;;
esac
MAGICDEF="0x47,0x45,0x43,0x51,0x50,0x30,0x31,0x$VBYTE"
echo "wire magic: GECQP01 0x$VBYTE (read from port/include/net/net.h)"

gcc -O2 -Wall -Iport/external/enet/include -DPROBE_MAGIC_BYTES="$MAGICDEF" \
    "$PROBE_SRC" "$LIB" -lwinmm -lws2_32 -o "$PROBE_EXE" 2>"$OUT/probe-build.log" || {
    echo "BAD: probe build failed"; cat "$OUT/probe-build.log"; exit 2; }
echo "probe built: $PROBE_EXE"

taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1

GE_NETCOOP=$STAGE GE_NETCOOPPROBE=1 \
    GE_NETUI_HOST=1 GE_NETUI_START=$STAGE GE_NETTRACE=${TRACE:-30} \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETCOOPPROBE=1 \
    GE_NETUI_JOIN=127.0.0.1 GE_NETTRACE=${TRACE:-30} \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES \
    "$EXE" > "$LOGC" 2>&1 &
CP=$!

# Wait until BOTH are mid-stage: the host emits NETTRACE lines, the client logs the
# follow launch. Bounded; on timeout we bail without sending the probe.
i=0
while :; do
    if grep -q "NETTRACE side=H" "$LOGH" 2>/dev/null &&
       grep -q "launching it here" "$LOGC" 2>/dev/null; then break; fi
    i=$((i + 1))
    if [ "$i" -ge 60 ]; then
        echo "TIMEOUT waiting for both sides to be mid-stage — probe not sent"
        taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
        wait "$HP" 2>/dev/null || true; wait "$CP" 2>/dev/null || true
        exit 2
    fi
    sleep 1
done
sleep 4   # settle: spawn/respawn pad snapping done, MOVE cadence steady

# Baseline: the last host trace sample before the probe window.
BASE=$(grep "NETTRACE side=H wire=1" "$LOGH" | tail -1)
BASE_F=$(echo "$BASE" | sed -n 's/.* f=\([0-9]*\).*/\1/p')
BASE_M=$(echo "$BASE" | sed -n 's/.* moverx=\([0-9]*\).*/\1/p')
echo "pre-probe  sample: f=$BASE_F moverx=$BASE_M"

"$PROBE_EXE" 127.0.0.1 27101 "$PCOUNT" "$PINTERVAL" 0 > "$LOGP" 2>&1 || {
    echo "BAD: probe exited non-zero"; tail -5 "$LOGP"; }
tail -2 "$LOGP"

POST=$(grep "NETTRACE side=H wire=1" "$LOGH" | tail -1)
POST_F=$(echo "$POST" | sed -n 's/.* f=\([0-9]*\).*/\1/p')
POST_M=$(echo "$POST" | sed -n 's/.* moverx=\([0-9]*\).*/\1/p')
DF=$((POST_F - BASE_F)); DM=$((POST_M - BASE_M))
echo "post-probe sample: f=$POST_F moverx=$POST_M (window: frames=$DF applied-moves=$DM, probe sent $PCOUNT MOVEs)"

deadline=$(( $(date +%s) + 420 ))
HD=; CD=
while :; do
    kill -0 "$HP" 2>/dev/null || HD=1
    kill -0 "$CP" 2>/dev/null || CD=1
    [ -n "$HD" ] && [ -n "$CD" ] && break
    if [ "$(date +%s)" -ge "$deadline" ]; then
        echo "TIMEOUT - killing both (a running game must never be killed; report this run)"
        taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true; break
    fi
    sleep 2
done
wait "$HP" && RH=0 || RH=$?
wait "$CP" && RC=0 || RC=$?
echo "stage=$STAGE HOST_RC=$RH CLIENT_RC=$RC"

OK=1
chk() { # <label> <log> <pattern> <want: >=1 | 0>
    n=$(grep -c "$3" "$2" || true)
    if { [ "$4" = 1 ] && [ "$n" -ge 1 ]; } || { [ "$4" = 0 ] && [ "$n" = 0 ]; }; then r=ok; else r=BAD; OK=0; fi
    echo "  [$r] $1 (count $n, want $4)"
}
[ "$RH" = 0 ] && [ "$RC" = 0 ] || { OK=0; echo "  [BAD] both processes exited cleanly"; }
chk "host: session drop logged for the hostile MOVE (kind 6)" "$LOGH" \
    "NET: dropping kind 6 from a peer outside the session" 1
chk "host: session drop logged for the hostile DOOR_USE (kind 17)" "$LOGH" \
    "NET: dropping kind 17 from a peer outside the session" 1
echo "  [info] hostile RESPAWN_REQ (kind 8) drops: $(grep -c 'NET: dropping kind 8 from a peer outside the session' "$LOGH" || true)"
echo "  [info] hostile NAME (kind 12) drops: $(grep -c 'NET: dropping kind 12 from a peer outside the session' "$LOGH" || true)"
chk "hostile NAME never applied (no PEEROUTSIDESESSION in the host log)" "$LOGH" "PEEROUTSIDESESSION" 0
chk "honest client name still applied (gate did not break the real path)" "$LOGH" \
    "display name is 'ClientPartner'" 1
chk "door handler never ran for the hostile peer (no NETDOOR: DOOR_USE lines)" "$LOGH" \
    "NETDOOR: DOOR_USE" 0
if [ "$DF" -ge 1 ] && [ "$DM" -ge 0 ] && [ "$DM" -le "$((DF + 2))" ]; then
    echo "  [ok] hostile MOVEs were not applied: applied-moves $DM <= frames $DF (+2)"
else
    OK=0; echo "  [BAD] applied-move growth $DM over $DF frames (probe sent $PCOUNT MOVEs)"
fi

echo "F1_PROBE=$OK"
[ "$OK" = 1 ] || exit 1
