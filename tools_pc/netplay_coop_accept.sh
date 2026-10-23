#!/bin/sh
# D1073 acceptance for the co-op GAME MODE (C1: the stage boots). One 2-process
# loopback session of a SOLO stage (default Bunker 1, stage id 9) started the
# UI way: the host sets GE_NETCOOP=<stage>, launches it through the front end's
# own start path, the client follows the host's STAGE_START (mode + difficulty
# ride in it). Both seats are scripted to walk (GE_NETDEMO=walk2). Intros:
# a 2P load skips the Bond-pan intro in retail (bondview_r.c:569) and the
# front-end start path never shows the attract, so the first frame is
# controllable and no shoot-skip is needed. Quit via GE_QUITFRAME (never kill
# a running game: BSOD 0x119 on exit otherwise).
#
# Asserts (each printed [ok]/[BAD]):
#   both rc=0; zero "NET: dropping" parse lines
#   the solo setup loaded on both sides (log line names the U<setup> file,
#     solo=1; no D988 absent-setup line)
#   both players spawned >= 100 units apart and each walked > 100 units
#   host COOPTICK: chrs>0, ai <= chrs, chrTick calls == 2 x anim advances (1 anim
#     advance per chr per frame although chrTick runs once per viewport pass)
#   client COOPTICK: ai == 0 and chrs == 0 on every frame
#   no MP time/kill end and no awards within the run
#   netplay_hashdiff.py --gate players exits 0 (other sections only reported)
#
# Usage: sh tools_pc/netplay_coop_accept.sh [stage=9] [frames=3600] [difficulty=0]
# Exit: 0 = COOP_ACCEPT=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
STAGE=${1:-9}; FRAMES=${2:-3600}; DIFF=${3:-0}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/coop-accept
mkdir -p "$OUT"
LOGH=$OUT/s$STAGE-host.log
LOGC=$OUT/s$STAGE-client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NETCOOP=$STAGE GE_NETCOOPDIFF=$DIFF GE_NETCOOPPROBE=1 GE_NETHASH=30 \
    GE_NETUI_HOST=1 GE_NETUI_START=$STAGE GE_NETDEMO=walk2 GE_NETTRACE=${TRACE:-60} \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETCOOPPROBE=1 GE_NETHASH=30 \
    GE_NETUI_JOIN=127.0.0.1 GE_NETDEMO=walk2 GE_NETTRACE=${TRACE:-60} \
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
echo "stage=$STAGE diff=$DIFF HOST_RC=$RH CLIENT_RC=$RC"
OK=1
[ "$RH" = 0 ] && [ "$RC" = 0 ] || OK=0
chk() { # <label> <log> <pattern> <want: 1|0>
    n=$(grep -c "$3" "$2" || true)
    if { [ "$4" = 1 ] && [ "$n" -ge 1 ]; } || { [ "$4" = 0 ] && [ "$n" = 0 ]; }; then r=ok; else r=BAD; OK=0; fi
    echo "  [$r] $1 (count $n, want $4)"
}
# "NET: dropping" alone also matches D1074's tile-ordinal SEARCH-FALLBACK
# warnings ("NET: dropping tile ordinal N ... (search fallback, session
# kept)") -- an intended validation path, not a parse failure. Gate on the
# real parse drops only (MOVE/STATE payload truncation, netplay.c).
chk "host: zero NET parse drops" "$LOGH" "NET: dropping \(MOVE\|STATE\):" 0
chk "client: zero NET parse drops" "$LOGC" "NET: dropping \(MOVE\|STATE\):" 0
chk "host: solo setup resolved" "$LOGH" "netcoop: stage $STAGE setup file 'U[^m].*(solo=1)" 1
chk "client: solo setup resolved" "$LOGC" "netcoop: stage $STAGE setup file 'U[^m].*(solo=1)" 1
chk "host: no D988 absent setup" "$LOGH" "D988: level $STAGE setup" 0
chk "client: no D988 absent setup" "$LOGC" "D988: level $STAGE setup" 0
chk "client: took the host's co-op mode" "$LOGC" "netcoop: client mode 1 difficulty $DIFF" 1
chk "host: no match end / awards" "$LOGH" "STAGE_END broadcast\|end-of-match\|mpCalculateAwards" 0
chk "client: no match end / awards" "$LOGC" "end-of-match\|returning to title" 0

# spawn separation, walking, and the COOPTICK / NETHASH checks
python -I - "$LOGH" "$LOGC" <<'PY' || OK=0
import math, re, sys
host, client = sys.argv[1], sys.argv[2]
ok = True

def say(good, msg):
    global ok
    print("  [%s] %s" % ("ok" if good else "BAD", msg))
    ok = ok and good

# NETTRACE side=H wire=0 f=60 pos=x,y,z  (host sees both wires)
tr = {}
for line in open(host, errors="replace"):
    if "NETTRACE side=" not in line:
        continue
    k = dict(re.findall(r"(\w+)=(\S+)", line))
    try:
        tr.setdefault(int(k["wire"]), []).append((int(k["f"]), tuple(float(v) for v in k["pos"].split(","))))
    except (KeyError, ValueError):
        pass
if 0 in tr and 1 in tr:
    p0, p1 = tr[0][0][1], tr[1][0][1]
    d = math.hypot(p0[0] - p1[0], p0[2] - p1[2])
    say(d >= 100.0, "spawn separation %.0f units (want >= 100) p0=%s p1=%s" % (d, p0, p1))
    for w in (0, 1):
        pts = [p for _, p in tr[w]]
        walked = max(math.dist(pts[0], p) for p in pts)
        say(walked > 100.0, "wire %d walked %.0f units (want > 100)" % (w, walked))
else:
    say(False, "NETTRACE samples for both wires (got %s)" % sorted(tr))

def ticks(path):
    rows = []
    for line in open(path, errors="replace"):
        m = re.search(r"COOPTICK f=(\d+) ai=(\d+) chrs=(\d+) anim_adv=(\d+) bgai=(\d+) ct=(\d+)", line)
        if m:
            rows.append(tuple(int(v) for v in m.groups()))
    return rows

h, c = ticks(host), ticks(client)
say(len(h) > 300 and len(c) > 300, "COOPTICK frames host=%d client=%d (want > 300 each)" % (len(h), len(c)))
if h:
    live = [r for r in h if r[2] > 0]
    say(len(live) > len(h) * 0.9, "host sim'd chrs on %d/%d frames" % (len(live), len(h)))
    say(all(r[1] <= r[2] for r in h), "host ai <= chrs every frame (max ai=%d, max chrs=%d)" % (max(r[1] for r in h), max(r[2] for r in h)))
    # ct counts every chrTick (both viewport passes at 2P); anim_adv only the
    # owner pass. ct == 2 * anim_adv proves chr animation advances once per
    # frame although chrTick runs once per viewport.
    bad = [r for r in h if r[5] != 2 * r[3]]
    say(not bad, "host chrTick calls == 2 x anim advances every frame (%d frames differ; max ct=%d, max anim_adv=%d)" % (len(bad), max(r[5] for r in h), max(r[3] for r in h)))
    print("        host ai/frame: min=%d max=%d  bgai/frame max=%d" % (min(r[1] for r in h), max(r[1] for r in h), max(r[4] for r in h)))
if c:
    say(all(r[1] == 0 and r[4] == 0 for r in c), "client ai == 0 and bgai == 0 every frame")
    say(all(r[2] == 0 for r in c), "client chrs == 0 every frame (max %d)" % max(r[2] for r in c))
sys.exit(0 if ok else 1)
PY

echo "--- hashdiff (gate: players) ---"
python -I tools_pc/netplay_hashdiff.py "$LOGH" "$LOGC" --gate players || OK=0
echo "COOP_ACCEPT=$OK"
[ "$OK" = 1 ]
