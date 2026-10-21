#!/bin/sh
# D1076 (R1) acceptance: co-op doors (host -> client replication, the client's
# USE request) on a door-capable route. One 2-process loopback session of a SOLO
# stage (default Bunker 1, stage id 9) started the UI way, GE_NETDEMO=walk2 +
# GE_NETDEMO_USE=1 on BOTH seats (stuck -> press USE, 300-frame cooldown),
# GE_NETHASH=10. Quit via GE_QUITFRAME (never kill a running game: BSOD 0x119).
#
# Asserts (each printed [ok]/[BAD]):
#   both rc=0; zero "NET: dropping" parse lines on both sides
#   >= 1 door opened on the host (NETDOOR: host door N state 0->1)
#   >= 1 client DOOR_USE accepted by the host
#   a seat left the spawn room (a NETUSE room change with a real previous room)
#   netplay_hashdiff.py --gate players,doors exits 0, with >= 1 joined sample in
#     which a door was not fully closed (the doors section is not vacuous)
#
# Usage: sh tools_pc/netplay_doors_accept.sh [stage=9] [frames=5400] [difficulty=0]
# Exit: 0 = DOORS_ACCEPT=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
STAGE=${1:-9}; FRAMES=${2:-5400}; DIFF=${3:-0}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/doors-accept
mkdir -p "$OUT"
LOGH=$OUT/s$STAGE-host.log
LOGC=$OUT/s$STAGE-client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NETCOOP=$STAGE GE_NETCOOPDIFF=$DIFF GE_NETHASH=10 GE_NETDOORPROBE=${PROBE:-1} \
    GE_NETUI_HOST=1 GE_NETUI_START=$STAGE GE_NETDEMO=walk2 GE_NETDEMO_USE=1 GE_NETTRACE=60 \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETHASH=10 GE_NETDOORPROBE=${PROBE:-1} \
    GE_NETUI_JOIN=127.0.0.1 GE_NETDEMO=walk2 GE_NETDEMO_USE=1 GE_NETTRACE=60 \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES "$EXE" > "$LOGC" 2>&1 &
CP=$!
deadline=$(( $(date +%s) + 300 ))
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
echo "stage=$STAGE diff=$DIFF HOST_RC=$RH CLIENT_RC=$RC"
OK=1
[ "$RH" = 0 ] && [ "$RC" = 0 ] || OK=0
chk() { # <label> <log> <pattern> <min count>
    n=$(grep -c "$3" "$2" || true)
    if [ "$4" = 0 ]; then
        if [ "$n" = 0 ]; then r=ok; else r=BAD; OK=0; fi
        echo "  [$r] $1 (count $n, want 0)"
    else
        if [ "$n" -ge "$4" ]; then r=ok; else r=BAD; OK=0; fi
        echo "  [$r] $1 (count $n, want >= $4)"
    fi
}
# "dropping tile ordinal" is C2's soft hint fallback (search used, session kept),
# not a parse drop: counted and reported, not asserted zero (D1076).
for side in host client; do
    f=$LOGH; [ $side = client ] && f=$LOGC
    n=$(grep 'NET: dropping' "$f" | grep -vc 'dropping tile ordinal' || true)
    t=$(grep -c 'dropping tile ordinal' "$f" || true)
    if [ "$n" = 0 ]; then r=ok; else r=BAD; OK=0; fi
    echo "  [$r] $side: zero NET parse drops (count $n, want 0; C2 tile-hint fallbacks, informational: $t)"
done
chk "host: >= 1 door opened (state 0->1)" "$LOGH" "NETDOOR: host door [0-9]* state 0->1" 1
chk "host: >= 1 client DOOR_USE accepted" "$LOGH" "NETDOOR: DOOR_USE ordinal [0-9]* accepted" 1
chk "client: applied >= 1 door event" "$LOGC" "NETDOOR: client door [0-9]* evt" 1

python -I - "$LOGH" "$LOGC" <<'PY' || OK=0
import re, sys
ok = True
def say(good, msg):
    global ok
    print("  [%s] %s" % ("ok" if good else "BAD", msg))
    ok = ok and good
left = {}
presses = {}
changed = {"H": 0, "C": 0}
for side, path in (("H", sys.argv[1]), ("C", sys.argv[2])):
    left[side] = 0; presses[side] = 0
    first = None
    for line in open(path, errors="replace"):
        m = re.search(r"NETUSE side=\w f=(\d+) room (-?\d+)->(-?\d+)", line)
        if m:
            a, b = int(m.group(2)), int(m.group(3))
            if a != -2 and a != b:
                left[side] += 1
        if "NETUSE side=" in line and " press door=" in line:
            presses[side] += 1
        if "NETUSE side=" in line and " CHANGED " in line:
            changed[side] += 1
    print("        side %s: USE presses=%d doors changed by a press=%d room changes (after spawn)=%d" % (side, presses[side], changed[side], left[side]))
say(left["H"] + left["C"] >= 1, "a seat left the spawn room (room changes H=%d C=%d)" % (left["H"], left["C"]))

# D1076 A2 (harness bug found by the maintainer: both seats closed each other's doors).
# (a) a door reaches fully open (NETDOORPOS pos >= 0.95) on BOTH host and client
for side, path in (("H", sys.argv[1]), ("C", sys.argv[2])):
    mx = 0.0
    for line in open(path, errors="replace"):
        m = re.search(r"NETDOORPOS side=\w f=\d+ ord=\d+ st=-?\d+ pos=([-0-9.]+)", line)
        if m:
            mx = max(mx, float(m.group(1)))
    say(mx >= 0.95, "side %s: a door reached fully open (max openPosition %.3f, want >= 0.95)" % (side, mx))
# (b) no open->closing caused by a DOOR_USE within 30 frames of the 0->1
open01 = {}
bad = 0; acc12 = 0; acc01 = 0
for line in open(sys.argv[1], errors="replace"):
    m = re.search(r"NETDOOR: host door (\d+) state 0->1 .* f=(\d+)", line)
    if m:
        open01[int(m.group(1))] = int(m.group(2))
    m = re.search(r"NETDOOR: DOOR_USE ordinal (\d+) accepted: state (\d)->(\d) f=(\d+)", line)
    if m:
        o, a, b, f = int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4))
        if (a, b) == (0, 1):
            acc01 += 1
        if (a, b) == (1, 2):
            acc12 += 1
            if o in open01 and 0 <= f - open01[o] <= 30:
                bad += 1
say(bad == 0, "no door closed by the other seat's DOOR_USE within 30 frames of its opening (count %d, want 0; accepted 0->1=%d, 1->2=%d)" % (bad, acc01, acc12))
say(acc01 >= 1, "the client's DOOR_USE opened a closed door on the host (accepted 0->1: %d)" % acc01)
# (c) a seat crossed to another room after it opened a door itself
first_open = {"H": None, "C": None}
crossed = {"H": 0, "C": 0}
for side, path in (("H", sys.argv[1]), ("C", sys.argv[2])):
    for line in open(path, errors="replace"):
        m = re.search(r"NETUSE side=\w f=(\d+) release .* (CHANGED|OBSERVED-CHANGE)", line)
        if m and first_open[side] is None:
            first_open[side] = int(m.group(1))
        m = re.search(r"NETUSE side=\w f=(\d+) room (-?\d+)->(-?\d+)", line)
        if m and first_open[side] is not None and int(m.group(2)) != -2 and int(m.group(2)) != int(m.group(3)) and int(m.group(1)) > first_open[side]:
            crossed[side] += 1
say(crossed["H"] + crossed["C"] >= 1, "a seat crossed into another room after opening a door (H=%d C=%d)" % (crossed["H"], crossed["C"]))
sys.exit(0 if ok else 1)
PY

echo "--- hashdiff (gate: players,doors) ---"
HD_OUT=$(python -I tools_pc/netplay_hashdiff.py "$LOGH" "$LOGC" --gate players,doors) && HD_RC=0 || HD_RC=$?
echo "$HD_OUT"
[ "$HD_RC" = 0 ] || OK=0
NOPEN=$(echo "$HD_OUT" | sed -n 's/.*doors.open *\([0-9]*\) of.*/\1/p')
if [ -n "$NOPEN" ] && [ "$NOPEN" -ge 1 ]; then
    echo "  [ok] doors section non-vacuous: $NOPEN joined sample(s) with a door not fully closed"
else
    echo "  [BAD] doors section vacuous: no joined sample had a door not fully closed"; OK=0
fi
echo "DOORS_ACCEPT=$OK"
[ "$OK" = 1 ]
