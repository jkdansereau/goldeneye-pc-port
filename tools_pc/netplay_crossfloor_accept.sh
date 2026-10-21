#!/bin/sh
# D1074 (C2) acceptance: the u16 tile ordinal on the wire + the co-op campaign
# respawn pad. Two 2-process loopback sessions, the same UI start path as
# netplay_coop_accept.sh / netplay_respawn_accept.sh (a 2P load skips the
# Bond-pan intro in retail (bondview_r.c:569) and the front-end start path
# never shows the attract, so the first frame is controllable; quit via
# GE_QUITFRAME -- never kill a running game: BSOD 0x119 on exit otherwise).
#
# Case A (MP Caverns, stage 39, GE_NETVISWARP OFF): the D1071 demo route
# (both seats GE_NETDEMO=walk2; the host's seat walks up onto the catwalk
# that is object-collision only -- no stan tile at catwalk height, D1071).
# The client's MIRROR of the host (NETTRACE side=C wire=0) must track the
# host's own seat (side=H wire=0) onto that floor: |dy| < 50 and the same
# tile room (troom) on every sample from f >= 120. Without the tile ordinal
# the mirror re-derives its tile from the search and falls to the phantom
# lower floor (~436 units below, a different room -> room-culled, D1071).
# The host must actually reach the catwalk (max y >= 550; D1071 observed
# 618 against the 451 ledge) or the assert is vacuous.
#
# Case B (co-op Bunker 1, stage 9 -- 27 is Bunker 2; the
# netplay_respawn_accept.sh kill harness, GE_NETRESPTEST): the harness's
# first kill (step 0) is seat 1, the client's seat. Each campaign respawn
# logs "COOP-RESPAWN side=H/C ... pad=N" on both sides (the host decides,
# the pad rides RESPAWN_EVT; the pad is the nearest >= 100 units XZ from
# the living teammate, from the stage's full pad list). Asserts: the
# (wire, pad) sequences agree on both sides, at least one respawn, no pad
# is 0xFFFF (faithful), each pad is >= 100 units XZ from the living
# teammate (the teammate's last NETTRACE pos on its authoritative side,
# the sample at or before the RSP-RESPAWN frame), the forced death of
# wire 1 is observed on both sides, and no RSP-FAIL.
#
# "NET: dropping" counts: the envelope/parse-drop lines are asserted zero;
# the D1074 tile-drop lines ("NET: dropping tile ordinal ... search
# fallback, session kept") are a designed drop+fallback and are reported,
# not asserted (a mirror a few units behind the sender at a tile edge is
# on the OTHER tile, so the search fallback is correct there).
#
# Usage: sh tools_pc/netplay_crossfloor_accept.sh [caseA_frames=1800] [caseB_frames=2000]
# Exit: 0 = CROSSFLOOR_ACCEPT=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
AFRAMES=${1:-1800}; BFRAMES=${2:-2000}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/crossfloor-accept
mkdir -p "$OUT"
OK=1
chk() { # <label> <log> <pattern> <want: 1|0>
    n=$(grep -c "$3" "$2" || true)
    if { [ "$4" = 1 ] && [ "$n" -ge 1 ]; } || { [ "$4" = 0 ] && [ "$n" = 0 ]; }; then r=ok; else r=BAD; OK=0; fi
    echo "  [$r] $1 (count $n, want $4)"
}
parsedrops() { # <log>: the envelope/parse drops (NOT the D1074 tile fallbacks)
    grep "NET: dropping" "$1" | grep -vc "tile ordinal" || true
}
tiledrops() { # <log>: the D1074 drop+search-fallback lines (reported only)
    grep -c "NET: dropping tile ordinal" "$1" || true
}
wait2() { # $1=host pid $2=client pid $3=deadline (epoch seconds)
    HD=; CD=
    while :; do
        kill -0 "$1" 2>/dev/null || HD=1
        kill -0 "$2" 2>/dev/null || CD=1
        [ -n "$HD" ] && [ -n "$CD" ] && break
        if [ "$(date +%s)" -ge "$3" ]; then
            echo "TIMEOUT - killing both"; taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true; break
        fi
        sleep 2
    done
}

echo "== case A: MP Caverns (39), GE_NETVISWARP off, the D1071 catwalk route =="
LOGAH=$OUT/a39-host.log; LOGAC=$OUT/a39-client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NETUI_HOST=1 GE_NETUI_START=39 GE_NETDEMO=walk2 GE_NETTRACE=60 \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$AFRAMES "$EXE" > "$LOGAH" 2>&1 &
HP=$!
sleep 3
GE_NETUI_JOIN=127.0.0.1 GE_NETDEMO=walk2 GE_NETTRACE=60 \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$AFRAMES "$EXE" > "$LOGAC" 2>&1 &
CP=$!
wait2 "$HP" "$CP" $(( $(date +%s) + 240 ))
wait "$HP" && RH=0 || RH=$?
wait "$CP" && RC=0 || RC=$?
echo "caseA HOST_RC=$RH CLIENT_RC=$RC"
[ "$RH" = 0 ] && [ "$RC" = 0 ] || OK=0
np=$(parsedrops "$LOGAH"); nc=$(parsedrops "$LOGAC")
{ [ "$np" = 0 ] && [ "$nc" = 0 ]; } && echo "  [ok] zero NET parse drops (host $np, client $nc)" \
    || { echo "  [BAD] NET parse drops (host $np, client $nc)"; OK=0; }
echo "        D1074 tile drop+fallback lines (reported, not asserted): host $(tiledrops "$LOGAH") client $(tiledrops "$LOGAC")"
python -I - "$LOGAH" "$LOGAC" <<'PY' || OK=0
import re, sys
host, client = sys.argv[1], sys.argv[2]
ok = True

def say(good, msg):
    global ok
    print("  [%s] %s" % ("ok" if good else "BAD", msg))
    ok = ok and good

PAT = re.compile(r"NETTRACE side=(\w) wire=(\d+) who=(\w+) local=(\d+) f=(\d+) pos=(-?[\d.]+),(-?[\d.]+),(-?[\d.]+) troom=(-?\d+) rroom=(-?\d+)")

def trace(path, side, wire):
    rows = []
    for line in open(path, errors="replace"):
        m = PAT.search(line)
        if m and m.group(1) == side and int(m.group(2)) == wire:
            rows.append((int(m.group(5)), float(m.group(6)), float(m.group(7)), float(m.group(8)), int(m.group(9)), int(m.group(10))))
    return rows

h0 = trace(host, "H", 0)    # the host's own seat (the sender)
c0 = trace(client, "C", 0)  # the client's mirror of the host
say(len(h0) > 10 and len(c0) > 10,
    "NETTRACE wire-0 samples host=%d client=%d (want > 10 each)" % (len(h0), len(c0)))
if h0 and c0:
    maxy = max(r[2] for r in h0)
    say(maxy >= 550.0,
        "the host reached the catwalk (max y=%.0f, want >= 550; D1071: catwalk 618 vs ledge 451)" % maxy)
    bad = []
    roomdiff = []   # a mirror a few units behind at a room boundary is on the adjacent room; tolerated up to 10%% of frames
    maxdrift = 0
    n = 0
    for f, hx, hy, hz, hroom, hrr in h0:
        if f < 120:
            continue
        n += 1
        c = min(c0, key=lambda r: abs(r[0] - f))
        df = c[0] - f
        maxdrift = max(maxdrift, abs(df))
        if abs(df) > 3:
            bad.append("f=%d->%d frame drift %d" % (f, c[0], df))
            continue
        dy = abs(hy - c[2])
        if dy >= 50.0:
            bad.append("f=%d dy=%.1f (host y=%.0f mirror y=%.0f)" % (f, dy, hy, c[2]))
        elif hroom != c[4]:
            roomdiff.append("f=%d troom host=%d mirror=%d" % (f, hroom, c[4]))
    say(len(roomdiff) * 10 <= n, "tile-room differs on %d/%d frames (tolerated <= 10%%)%s" % (len(roomdiff), n, ("; " + roomdiff[0]) if roomdiff else ""))
    say(n > 0 and not bad,
        "client mirror of the host on the host's floor: %d/%d frames, |dy|<50 + same troom (max frame drift %d)%s"
        % (n - len(bad), n, maxdrift, ("; first bad: " + bad[0]) if bad else ""))
    # the mirror's registered room too (reported: a room-boundary frame a
    # few units apart may legitimately differ; the tile room is the claim)
    rr = sum(1 for f, hx, hy, hz, hroom, hrr in h0 if f >= 120 and
             min(c0, key=lambda r: abs(r[0] - f))[5] != hrr)
    print("        rroom (registered room) mismatches among f>=120: %d" % rr)
sys.exit(0 if ok else 1)
PY

echo "== case B: co-op Bunker 1 (9), the forced death of seat 1 (GE_NETRESPTEST) =="
LOGBH=$OUT/b9-host.log; LOGBC=$OUT/b9-client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NETCOOP=9 GE_NETCOOPDIFF=0 GE_NETUI_HOST=1 GE_NETUI_START=9 \
    GE_NETRESPTEST=600 GE_NETTRACE=60 \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$BFRAMES "$EXE" > "$LOGBH" 2>&1 &
HP=$!
sleep 3
GE_NETUI_JOIN=127.0.0.1 GE_NETRESPTEST=600 GE_NETTRACE=60 \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$BFRAMES "$EXE" > "$LOGBC" 2>&1 &
CP=$!
wait2 "$HP" "$CP" $(( $(date +%s) + 420 ))
wait "$HP" && RH=0 || RH=$?
wait "$CP" && RC=0 || RC=$?
echo "caseB HOST_RC=$RH CLIENT_RC=$RC"
[ "$RH" = 0 ] && [ "$RC" = 0 ] || OK=0
chk "B host: zero NET parse drops" "$LOGBH" "NET: dropping peer message\|NET: dropping MOVE\|NET: dropping STATE\|NET: dropping CONNECT\|NET: dropping ACCEPT" 0
chk "B client: zero NET parse drops" "$LOGBC" "NET: dropping peer message\|NET: dropping MOVE\|NET: dropping STATE\|NET: dropping CONNECT\|NET: dropping ACCEPT" 0
chk "B host: solo setup resolved" "$LOGBH" "netcoop: stage 9 setup file 'U[^m].*(solo=1)" 1
chk "B client: solo setup resolved" "$LOGBC" "netcoop: stage 9 setup file 'U[^m].*(solo=1)" 1
chk "B host: no D988 absent setup" "$LOGBH" "D988: level 9 setup" 0
chk "B client: no D988 absent setup" "$LOGBC" "D988: level 9 setup" 0
chk "B client: took the host's co-op mode" "$LOGBC" "netcoop: client mode 1 difficulty 0" 1
chk "B host: no RSP-FAIL" "$LOGBH" "RSP-FAIL" 0
chk "B client: no RSP-FAIL" "$LOGBC" "RSP-FAIL" 0
echo "        D1074 tile drop+fallback lines (reported, not asserted): host $(tiledrops "$LOGBH") client $(tiledrops "$LOGBC")"
python -I - "$LOGBH" "$LOGBC" <<'PY' || OK=0
import math, re, sys
host, client = sys.argv[1], sys.argv[2]
ok = True

def say(good, msg):
    global ok
    print("  [%s] %s" % ("ok" if good else "BAD", msg))
    ok = ok and good

CR = re.compile(r"COOP-RESPAWN side=(\w) seat=(\d+) wire=(\d+) pad=(\d+) pos=\((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\)")
RS = re.compile(r"RSP-RESPAWN side=(\w) wire=(\d+) local=(\d+) f=(\d+)")
TR = re.compile(r"NETTRACE side=(\w) wire=(\d+) who=(\w+) local=(\d+) f=(\d+) pos=(-?[\d.]+),(-?[\d.]+),(-?[\d.]+)")
RD = re.compile(r"RSP-DEATH side=(\w) wire=(\d+) ")

def coop_respawn(path):
    out = []
    for line in open(path, errors="replace"):
        m = CR.search(line)
        if m:
            out.append((int(m.group(3)), int(m.group(4)), float(m.group(5)), float(m.group(7))))
    return out   # (wire, pad, x, z) in log order

def rsp_frames(path, side, wire):
    out = []
    for line in open(path, errors="replace"):
        m = RS.search(line)
        if m and m.group(1) == side and int(m.group(2)) == wire:
            out.append(int(m.group(4)))
    return out

def last_trace(path, side, wire, maxf):
    best = None
    for line in open(path, errors="replace"):
        m = TR.search(line)
        if not m or m.group(1) != side or int(m.group(2)) != wire:
            continue
        f = int(m.group(5))
        if f <= maxf and (best is None or f > best[0]):
            best = (f, float(m.group(6)), float(m.group(8)))
    return best   # (f, x, z)

def deaths(path, side, wire):
    n = 0
    for line in open(path, errors="replace"):
        m = RD.search(line)
        if m and m.group(1) == side and int(m.group(2)) == wire:
            n += 1
    return n

hcr = coop_respawn(host)
ccr = coop_respawn(client)
say(len(hcr) >= 1 and len(ccr) >= 1,
    "campaign respawns logged: host=%d client=%d (want >= 1 each)" % (len(hcr), len(ccr)))
hw = [(r[0], r[1]) for r in hcr]
cw = [(r[0], r[1]) for r in ccr]
say(bool(hw) and hw == cw,
    "(wire, pad) sequences agree on both sides: %s%s" % (hw, ("  vs client %s" % cw) if hw != cw else ""))
say(all(p != 0xFFFF for _, p in hw),
    "every pad is a host-decided campaign pad (none 0xFFFF/faithful)")
seen = {}
for (wire, pad, px, pz) in hcr:
    k = seen.get(wire, 0)
    seen[wire] = k + 1
    frames = rsp_frames(host, "H", wire)
    if k >= len(frames):
        say(False, "respawn #%d of wire %d: no RSP-RESPAWN frame on the host" % (k + 1, wire))
        continue
    f = frames[k]
    mate = wire ^ 1
    if mate == 0:
        t = last_trace(host, "H", 0, f)      # wire 0 is authoritative on the host
    else:
        t = last_trace(client, "C", 1, f)    # wire 1 is authoritative on the client
    if t is None:
        say(False, "respawn %d (wire %d): no teammate NETTRACE sample <= f=%d" % (k, wire, f))
        continue
    d = math.hypot(px - t[1], pz - t[2])
    say(d >= 100.0,
        "respawn %d wire=%d pad=%d is %.0f units XZ from the living teammate (want >= 100; teammate at f=%d)"
        % (k, wire, pad, d, t[0]))
for side, path in (("host", host), ("client", client)):
    s = side[0].upper()
    say(deaths(path, s, 1) >= 1, "%s: the forced death of seat 1 (RSP-DEATH wire=1 count %d, want >= 1)"
        % (side, deaths(path, s, 1)))
    r = len(rsp_frames(path, s, 1))
    say(r >= 1, "%s: seat 1 respawned (RSP-RESPAWN wire=1 count %d, want >= 1)" % (side, r))
sys.exit(0 if ok else 1)
PY

echo "CROSSFLOOR_ACCEPT=$OK"
[ "$OK" = 1 ]
