#!/bin/sh
# D1091/D1092 co-op campaign v1 matrix: for every v1 co-op stage, run ONE
# remote host+client pair (tools_pc/remote_coop_pair.sh), strictly
# sequential, that boots the stage in campaign co-op, probes the stage texture
# pool (GE_D85TEX), and ends the mission through the host harness
# (GE_NETCOOPENDTEST) so MISSION_END + the solo report run on both roles.
# Prints one line per stage plus V1MATRIX_PASS=1|0.
#
# Usage: sh tools_pc/netplay_coop_v1matrix.sh <ssh-host> <remote-dir> [frames=1800] ["id id ..."]
#   Default stage list = the netmenu.c kCoopStages list, every campaign
#   mission in campaign order (D1093): Dam 33, Facility 34, Runway 35,
#   Surface 1 36, Bunker 1 9, Silo 20, Frigate 26, Surface 2 43, Bunker 2 27,
#   Statue 22, Archives 24, Streets 29, Depot 30, Train 25, Jungle 37,
#   Control 23, Caverns 39, Cradle 41, Aztec 28, Egyptian 32.
# Needs a current build-pc-online exe (copied by remote_coop_pair.sh).
# PASS per stage: a solo 'U...' setup file, 0 pool-full and 0 FAULT lines on
# both roles, MISSION_END sent (host) + applied (client), the report menu on
# both roles, and GE_QUITFRAME quit on both roles.
set -u
H=${1:?ssh host}
RD=${2:?remote dir}
FR=${3:-1800}
STAGES=${4:-"33 34 35 36 9 20 26 43 27 22 24 29 30 25 37 23 39 41 28 32"}
END=$((FR / 2))   # the harness counts stage frames; GE_QUITFRAME counts from boot
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUTROOT="$ROOT/scratch/out/v1matrix"
mkdir -p "$OUTROOT"
echo "v1matrix: branch $(git -C "$ROOT" rev-parse --abbrev-ref HEAD) tip $(git -C "$ROOT" rev-parse --short HEAD)" \
     "exe md5 $(md5sum "$ROOT/build-pc-online/ge007.x86_64.exe" | cut -c1-8) $(date +%F)"
allok=1
for st in $STAGES; do
    o="$OUTROOT/s$st"
    rm -rf "$o"
    sh "$ROOT/tools_pc/remote_coop_pair.sh" "$H" "$RD" "$st" "$FR" "$o" \
        GE_D85TEX=1 GE_NETCOOPENDTEST=$END > "$o.log" 2>&1
    h="$o/host.log"; c="$o/client.log"
    cnt() { grep -c "$1" "$2" 2>/dev/null || true; }
    setup=$(grep -ohE "setup file 'U[A-Za-z]*'" "$h" 2>/dev/null | head -1)
    pf="$(cnt pool-full "$h")/$(cnt pool-full "$c")"
    ft="$(cnt FAULT "$h")/$(cnt FAULT "$c")"
    en="$(cnt 'MISSION_END send' "$h")/$(cnt 'MISSION_END apply' "$c")"
    rp="$(cnt 'report menu' "$h")/$(cnt 'report menu' "$c")"
    qt="$(cnt 'quit requested' "$h")/$(cnt 'quit requested' "$c")"
    ok=1
    [ -n "$setup" ] || ok=0
    [ "$pf" = "0/0" ] || ok=0
    [ "$ft" = "0/0" ] || ok=0
    [ "$en" = "1/1" ] || ok=0
    [ "$rp" = "1/1" ] || ok=0
    [ "$qt" = "1/1" ] || ok=0
    grep -q TIMEOUT "$o.log" && ok=0
    [ $ok = 1 ] || allok=0
    echo "stage=$st $( [ $ok = 1 ] && echo PASS || echo FAIL ) $setup poolfull=$pf fault=$ft end=$en report=$rp quit=$qt"
done
echo "V1MATRIX_PASS=$allok"
[ $allok = 1 ]
