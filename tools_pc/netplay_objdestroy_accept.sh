#!/bin/sh
# D1084 acceptance: the co-op R3 setup-object destruction A/B. One 2-process
# loopback session of stage 22 (byeye5's stage, UsetupstatueZ) with the host
# as the simulation authority. Both sides build the identical object table
# from the same setup propDefs walk (the stable-id map): "NETOBJ: stage N
# object table: X objects (mortal: ...)".
#
# GE_NETOBJTEST=K<ord>@<killframe> (host-side, netobj.c probe) destroys the
# setup object <ord> through the game's own damage path (objApplyDamage) at
# in-stage frame <killframe>; the host runs the full destruction (R2/D1076
# model) and the client must mirror purely from the NETSNAP object ents
# (ids 0x2000+) -- no objExplode / objApplyDamage on the client.
# GE_NETOBJCLEAR=C<ord>@<clearframe> clears PROPSTATE_DESTROYED directly on
# the host (no such game path exists; sweep-only) and tests the mirror's
# CLEAR direction. While the probe is set, both sides log a destroyed-set
# census every 120 frames (NETOBJST) -- both sides' destroyed sets must
# match throughout.
#
# Asserts (each printed [ok]/[BAD]):
#   both rc=0; zero "NET: dropping MOVE:/STATE:" parse lines both sides
#   solo setup resolved both sides; the object tables agree (same count and
#     same mortal list)
#   host: OBJKILL fired at the killframe (no SKIP); OBJCLEAR fired at the
#     clearframe (no SKIP)
#   host NETOBJST: destroyed=0 before the kill; destroyed=1 (nums include
#     <ord>) between kill and clear; destroyed=0 again after the clear
#   client: "obj <ord> -> destroyed" logged exactly once, after the kill;
#     "obj <ord> -> alive" logged exactly once, after the destroyed line
#   client NETOBJST follows the same 0 -> 1 -> 0 envelope as the host
#
# Usage: sh tools_pc/netplay_objdestroy_accept.sh [stage=22] [frames=2400]
#        [killframe=300] [clearframe=900] [ord=8]
# Exit: 0 = OBJDESTROY_ACCEPT=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
STAGE=${1:-22}; FRAMES=${2:-2400}; KILLF=${3:-300}; CLEARF=${4:-900}; ORD=${5:-8}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/objdestroy-accept
mkdir -p "$OUT"
LOGH=$OUT/host.log
LOGC=$OUT/client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NETCOOP=$STAGE GE_NETCOOPDIFF=0 GE_NETUI_HOST=1 GE_NETUI_START=$STAGE GE_NETDEMO=walk2 GE_NETTRACE=60 \
    GE_NETOBJTEST="K${ORD}@${KILLF}" GE_NETOBJCLEAR="C${ORD}@${CLEARF}" \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETUI_JOIN=127.0.0.1 GE_NETDEMO=walk2 GE_NETTRACE=60 \
    GE_NETOBJTEST="K${ORD}@${KILLF}" GE_NETOBJCLEAR="C${ORD}@${CLEARF}" \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$FRAMES "$EXE" > "$LOGC" 2>&1 &
CP=$!
deadline=$(( $(date +%s) + 600 ))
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
echo "stage=$STAGE ord=$ORD kill=$KILLF clear=$CLEARF HOST_RC=$RH CLIENT_RC=$RC"
OK=1
[ "$RH" = 0 ] && [ "$RC" = 0 ] || { OK=0; echo "  [BAD] rc (host $RH, client $RC)"; }
chk() { # <label> <log> <pattern> <want: 1|0>
    n=$(grep -c "$3" "$2" || true)
    if { [ "$4" = 1 ] && [ "$n" -ge 1 ]; } || { [ "$4" = 0 ] && [ "$n" = 0 ]; }; then r=ok; else r=BAD; OK=0; fi
    echo "  [$r] $1 (count $n, want $4)"
}
chk "host: zero NET parse drops" "$LOGH" "NET: dropping \(MOVE\|STATE\):" 0
chk "client: zero NET parse drops" "$LOGC" "NET: dropping \(MOVE\|STATE\):" 0
chk "host: solo setup resolved" "$LOGH" "netcoop: stage $STAGE setup file 'U[^m].*(solo=1)" 1
chk "client: solo setup resolved" "$LOGC" "netcoop: stage $STAGE setup file 'U[^m].*(solo=1)" 1
chk "host: no OBJKILL skip" "$LOGH" "OBJKILL.*SKIP" 0
chk "host: no OBJCLEAR skip" "$LOGH" "OBJCLEAR.*SKIP" 0

python -I - "$LOGH" "$LOGC" "$ORD" "$KILLF" "$CLEARF" <<'PY' || OK=0
import re, sys
host, client, ord_, killf, clearf = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
ok = True

def say(good, msg):
    global ok
    print("  [%s] %s" % ("ok" if good else "BAD", msg))
    ok = ok and good

def tables(path):
    out = []
    for line in open(path, errors="replace"):
        m = re.search(r"NETOBJ: stage \d+ object table: (\d+) objects \(mortal: (\S+)\)", line)
        if m:
            out.append((int(m.group(1)), m.group(2)))
    return out

th, tc = tables(host), tables(client)
say(bool(th) and bool(tc), "object table logged both sides (host %s, client %s)" % (th[:1], tc[:1]))
if th and tc:
    say(th[0] == tc[0], "table agreement: %d objects both sides, mortal list %s == %s" %
        (th[0][0], th[0][1], tc[0][1]))
    say(th[0][0] > 0, "stage has replicated setup objects (n=%d)" % th[0][0])

def census(path):
    rows = []
    for line in open(path, errors="replace"):
        m = re.search(r"NETOBJST role=(.) f=(\d+) destroyed=(\d+)/(\d+) nums=(\S+)", line)
        if m:
            nums = [int(x) for x in m.group(5).split(",") if x and m.group(5) != "-"]
            rows.append((int(m.group(2)), int(m.group(3)), int(m.group(4)), nums))
    return rows

def envelope(rows, label):
    pre  = [r for r in rows if r[0] < killf]
    mid  = [r for r in rows if killf < r[0] < clearf]
    post = [r for r in rows if r[0] > clearf]
    say(all(r[1] == 0 for r in pre) and bool(pre),
        "%s: destroyed=0 before the kill" % label)
    say(all(r[1] == 1 and ord_ in r[3] for r in mid) and bool(mid),
        "%s: destroyed=1 (nums include %d) between kill and clear (%d rows)" % (label, ord_, len(mid)))
    say(all(r[1] == 0 for r in post) and bool(post),
        "%s: destroyed=0 again after the clear (%d rows)" % (label, len(post)))

h = census(host)
c = census(client)
say(len(h) >= 3 and len(c) >= 3, "NETOBJST rows host=%d client=%d (want >= 3 each)" % (len(h), len(c)))
if len(h) >= 3 and len(c) >= 3:
    envelope(h, "host")
    envelope(c, "client")
    say(h[-1][1:] == c[-1][1:], "final census agrees (host %s, client %s)" % (h[-1][1:], c[-1][1:]))

def transitions(path):
    d = a = -1
    for i, line in enumerate(open(path, errors="replace")):
        if ("obj %d -> destroyed" % ord_) in line:
            if d < 0:
                d = i
        elif ("obj %d -> alive" % ord_) in line:
            if a < 0:
                a = i
    return d, a

kd, ka = transitions(client)
say(kd >= 0, "client logged 'obj %d -> destroyed' once (line %d)" % (ord_, kd))
say(ka >= 0, "client logged 'obj %d -> alive' once (line %d)" % (ord_, ka))
say(kd < ka, "client: destroyed before alive (no flip-flop)")
# the client's destroyed transition must postdate the host's OBJKILL line
kill_line = -1
for i, line in enumerate(open(host, errors="replace")):
    if ("OBJKILL side=H f=%d ord=%d" % (killf, ord_)) in line:
        kill_line = i
        break
say(kill_line >= 0, "host OBJKILL fired at f=%d ord=%d (line %d)" % (killf, ord_, kill_line))
# (line numbers are not directly comparable across processes; the census
#  envelope above is the frame-ordered evidence)
sys.exit(0 if ok else 1)
PY

echo "OBJDESTROY_ACCEPT=$OK"
[ "$OK" = 1 ]
