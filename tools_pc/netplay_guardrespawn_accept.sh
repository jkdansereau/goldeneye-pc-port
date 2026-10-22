#!/bin/sh
# D1083 acceptance: the co-op R2b guard-respawn A/B. One 2-process loopback
# session of stage 22 (byeye5's stage, UsetupstatueZ) with the host's stage
# AI as the guard authority. GE_NETGUARDKILL=<KILLF>@8,9 (host-side,
# D1083 probe in coopmode.c) deterministically kills setup guards chrnum 8/9
# through the game's own death path at in-stage frame KILLF; the stage AI
# then recycles the corpse slots and respawns the SAME chrnums (~150f later,
# byeye5 timing). The D1083 fix under test: the client's netchr.c spawn gate
# re-spawns a freed+reused chrnum (pre-fix the permanent s_everHad rejection
# left the client at 3 guards while the host ran 5, permanently).
#
# GUARDST (both sides, every 30 frames while GE_NETGUARDKILL is set): the
# local guard-record census using the spawn-gate's own "ok" test, so both
# sides' post-respawn chrnum sets are directly comparable.
#
# Asserts (each printed [ok]/[BAD]):
#   both rc=0; zero "NET: dropping" parse lines; solo setup resolved both sides
#   host: GUARDKILL killed chr 8 and 9 (no SKIP); no player death (RESPAWN lines)
#   host GUARDST: pre-kill baseline >= 5 and stable; post-kill dip to <= B-1
#     (a corpse freed before the respawn); final 3 lines equal, >= B, nums
#     include 8 and 9 (the AI respawned the same chrnums)
#   client GUARDST: final 3 lines equal and == host final (no desync, no
#     duplicate actors); nums include 8 and 9; 8/9 reappear within KILLF+900;
#     no "NETSNAP: dropping entity chrnum 8/9" after the client's 8/9
#     reappear (the startup unknownchr transient is allowed before it)
#   D1085: client NETSNAP-CLI unknownchr=0 on every line (post-gate drops
#     are the real signal; the first-30-frames startup-gate blind window is
#     counted separately as blind=N and reported, not gated); the client's
#     first non-empty GUARDST set == the host's (initial setup counts match)
#
# Usage: sh tools_pc/netplay_guardrespawn_accept.sh [stage=22] [frames=2600]
#        [killframe=1500] [killchrs=8,9] [difficulty=0]
# Exit: 0 = GUARDRESPAWN_ACCEPT=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
STAGE=${1:-22}; FRAMES=${2:-2600}; KILLF=${3:-1500}; KILLCHRS=${4:-8,9}; DIFF=${5:-0}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/guardrespawn-accept
mkdir -p "$OUT"
LOGH=$OUT/host.log
LOGC=$OUT/client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NETCOOP=$STAGE GE_NETCOOPDIFF=$DIFF GE_NETCOOPPROBE=1 GE_NETCOOPDMG=1 \
    GE_NETUI_HOST=1 GE_NETUI_START=$STAGE GE_NETDEMO=walk2 GE_NETTRACE=${TRACE:-60} \
    GE_NETGUARDKILL="$KILLF@$KILLCHRS" \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$FRAMES "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETCOOPPROBE=1 GE_NETCOOPDMG=1 \
    GE_NETUI_JOIN=127.0.0.1 GE_NETDEMO=walk2 GE_NETTRACE=${TRACE:-60} \
    GE_NETGUARDKILL="$KILLF@$KILLCHRS" \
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
echo "stage=$STAGE diff=$DIFF kill=$KILLF@$KILLCHRS HOST_RC=$RH CLIENT_RC=$RC"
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
for CH in $(echo "$KILLCHRS" | tr ',' ' '); do
    chk "host: GUARDKILL killed chr $CH" "$LOGH" "GUARDKILL side=H f=$KILLF chr=$CH killed via the game" 1
done
chk "host: no GUARDKILL skip" "$LOGH" "GUARDKILL side=H.*SKIP" 0
chk "host: no player death (RESPAWN)" "$LOGH" "RESPAWN_REQ\|RESPAWN_EVT" 0
chk "client: no player death (RESPAWN)" "$LOGC" "RESPAWN_REQ\|RESPAWN_EVT" 0

python -I - "$LOGH" "$LOGC" "$KILLF" "$KILLCHRS" <<'PY' || OK=0
import re, sys
host, client, killf, killchrs = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
want = {int(x) for x in killchrs.split(",")}
ok = True

def say(good, msg):
    global ok
    print("  [%s] %s" % ("ok" if good else "BAD", msg))
    ok = ok and good

def guardst(path):
    rows = []
    for i, line in enumerate(open(path, errors="replace")):
        m = re.search(r"GUARDST side=(.) f=(\d+) guards=(\d+) nums=(.*)", line)
        if m:
            nums = {int(x) for x in m.group(4).split(",") if x}
            rows.append((int(m.group(2)), int(m.group(3)), nums, i, m.group(1)))
    return rows

h = guardst(host)
c = guardst(client)
say(len(h) > 20 and len(c) > 20, "GUARDST rows host=%d client=%d (want > 20 each)" % (len(h), len(c)))
if len(h) < 20 or len(c) < 20:
    sys.exit(1)

pre = [r for r in h if r[0] < killf]
post = [r for r in h if r[0] > killf]
B = max(r[1] for r in pre)
say(B >= 5, "host pre-kill baseline %d guards (want >= 5)" % B)
say(pre[-1][1] == B, "host stable at baseline before the kill (last pre-kill %d, baseline %d)" % (pre[-1][1], B))
dip = [r for r in post if r[1] <= B - 1]
say(bool(dip), "host post-kill dip to <= %d (a corpse freed before the respawn)" % (B - 1))
if dip:
    print("        host dip: f=%d guards=%d (min over post-kill: %d)" %
          (min(dip)[0], min(dip)[1], min(r[1] for r in post)))
last3 = h[-3:]
M = last3[0][1]
say(all(r[1] == M for r in last3), "host final 3 GUARDST lines equal (%s)" %
    ",".join(str(r[1]) for r in h[-6:]))
say(M >= B, "host final %d >= baseline %d (fully recovered)" % (M, B))
say(want <= last3[-1][2], "host final nums %s include %s" %
    (",".join(map(str, sorted(last3[-1][2]))), ",".join(map(str, sorted(want)))))

clast3 = c[-3:]
C = clast3[0][1]
say(all(r[1] == C for r in clast3), "client final 3 GUARDST lines equal (%s)" %
    ",".join(str(r[1]) for r in c[-6:]))
say(C == M, "client final %d == host final %d (converged, no duplicate actors)" % (C, M))
say(want <= clast3[-1][2], "client final nums %s include %s (the D1083 re-spawn)" %
    (",".join(map(str, sorted(clast3[-1][2]))), ",".join(map(str, sorted(want)))))
say(max(r[1] for r in c) <= max(r[1] for r in h),
    "client max %d <= host max %d (no duplication)" % (max(r[1] for r in c), max(r[1] for r in h)))

resp = [r for r in c if want <= r[2]]
say(bool(resp), "client 8/9 present in a GUARDST window (the re-spawn happened)")
if resp:
    rf = resp[0][0]
    say(rf <= killf + 900, "client 8/9 reappear at f=%d (within killf+900=%d)" % (rf, killf + 900))
    reap_line = resp[0][3]
    late = 0
    lineno = 0
    for line in open(client, errors="replace"):
        if lineno > reap_line:
            for w in want:
                if ("NETSNAP: dropping entity chrnum %d" % w) in line:
                    late += 1
        lineno += 1
    say(late == 0, "client: no 'NETSNAP: dropping entity' for %s after the re-appearance" %
        ",".join(map(str, sorted(want))))

# D1085: the startup-gate blind window. The client's own setup load is not
# complete for the first 30 snapshot frames, so host guard entities seen
# then cannot be applied or spawned -- EXPECTED, and counted separately
# (blind=) since the local load creates the same chrnums (deterministic
# setup) and host state applies from frame 31. Past the gate a drop is a
# real signal, so unknownchr=0 is now a CLEAN gate (it used to include the
# startup transient, which is why 'initial setup counts match' could not
# be asserted before).
cs = []
for line in open(client, errors="replace"):
    m = re.search(r"unknownchr=(\d+) blind=(\d+)", line)
    if m:
        cs.append((int(m.group(1)), int(m.group(2))))
say(bool(cs), "client NETSNAP-CLI lines carry unknownchr + blind counters (n=%d)" % len(cs))
if cs:
    say(max(u for u, b in cs) == 0, "client unknownchr=0 (no post-gate drops -- the real-signal gate)")
    print("        startup-gate blind drops: %d (expected at setup-load lag; the %d-note summary is the only log)" %
          (max(b for u, b in cs), max(b for u, b in cs)))
chost0 = next((r for r in h if r[2]), None)
clien0 = next((r for r in c if r[2]), None)
say(chost0 is not None and clien0 is not None and clien0[2] == chost0[2],
    "initial setup counts match once loaded (client first non-empty GUARDST %s == host %s)" %
    (",".join(map(str, sorted(clien0[2]))) if clien0 else "-",
     ",".join(map(str, sorted(chost0[2]))) if chost0 else "-"))
sys.exit(0 if ok else 1)
PY

echo "GUARDRESPAWN_ACCEPT=$OK"
[ "$OK" = 1 ]
