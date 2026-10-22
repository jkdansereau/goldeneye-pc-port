#!/bin/sh
# D1082 evidence harness: the scripted side of the post-respawn "client input
# freeze" report. Same UI start path as netplay_respawn_accept.sh (stage 27,
# UI start; quit via GE_QUITFRAME -- never kill a running game: BSOD 0x119
# on exit otherwise). GE_NETRESPTEST=300 makes the host kill the client's
# seat once the stage is in (~f=287 client clock) and the auto-A respawn
# press brings it back (~f=680-700). GE_NETDEMO=walk2 drives both seats'
# local sims; GE_NETBTNPROBE=1 adds the D1082 probe log (input.c
# inputNetLocalSampleGet): the sender side of the client's MOVE capture
# (btn/sx/sy/aim/yaw/pitch/crouch/dead + SDL keyboard/mouse focus kf/mf),
# every 30 in-stage frames.
#
# NOTE: the auto-A (npRespPress) ORs into the joy ring in npFillSample,
# AFTER the mirror copy NETBTN logs -- so the death-window button values
# show the demo input (C-up 0x0008), NOT 0x8008. The respawn happening at
# all is the proof the auto-A worked.
#
# What this proves / refutes: the D1082 manual-session signature (frozen
# client yaw + position while MOVEs keep arriving as neutral) did NOT
# reproduce in the scripted harness -- the client's local sim (buttons,
# camera, walk) and the host's view of it stay healthy through the
# death+respawn. The probe + assertions below are the regression gate for
# THAT. Window focus (kf/mf in NETBTN) is LOGGED but never asserted: in
# the harness context the client window is not always granted focus (it
# opens behind the agent terminal), and the demo override runs regardless
# of focus. In the MANUAL follow-up (maintainer, both windows,
# GE_NETBTNPROBE=1) the kf/mf trace discriminates: kf=0/mf=0 during the
# freeze -> window focus (a port QoL/input issue, separate lane); kf=1
# with btn=0 and a static yaw while the client keyboard is used -> an
# input-path bug (inputUpdate/inputComputePad).
#
# Frame clocks: the two processes pace independently (wall-clock drift,
# D966 class), so every cross-side anchor uses each side's OWN RSP-RESPAWN
# observation of wire 1, never the other side's frame number. The host
# clock runs slower; the frame budget is sized for the host (it must live
# >= 300 frames past its own observation of the respawn).
#
# Usage: sh tools_pc/netplay_d1082_probe.sh [host_frames=1600] [client_frames=2600] [start=300]
# Exit: 0 = D1082_PROBE_OK=1.
set -e
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"
HFRAMES=${1:-1600}; CFRAMES=${2:-2600}; START=${3:-300}
EXE=build-pc-online/ge007.x86_64.exe
OUT=data/d1082-probe
mkdir -p "$OUT"
LOGH=$OUT/host.log
LOGC=$OUT/client.log
taskkill //F //IM ge007.x86_64.exe >/dev/null 2>&1 || true
sleep 1
GE_NETUI_HOST=1 GE_NETUI_START=27 GE_NETRESPTEST=$START GE_NETDEMO=walk2 \
    GE_NETBTNPROBE=1 GE_NETTRACE=30 \
    GE_WINRECT=${WINRECT_H:-20,40,640,480} GE_NET_NAME=HostBond GE_QUITFRAME=$HFRAMES \
    "$EXE" > "$LOGH" 2>&1 &
HP=$!
sleep 3
GE_NETUI_JOIN=127.0.0.1 GE_NETRESPTEST=$START GE_NETDEMO=walk2 \
    GE_NETBTNPROBE=1 GE_NETTRACE=30 \
    GE_WINRECT=${WINRECT_C:-680,40,640,480} GE_NET_NAME=ClientPartner GE_QUITFRAME=$CFRAMES \
    "$EXE" > "$LOGC" 2>&1 &
CP=$!
deadline=$(( $(date +%s) + 420 ))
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
echo "host_frames=$HFRAMES client_frames=$CFRAMES start=$START HOST_RC=$RH CLIENT_RC=$RC"
python - "$LOGH" "$LOGC" "$RH" "$RC" <<'EOF'
import re, sys
dh = open(sys.argv[1], errors='replace').read()
dc = open(sys.argv[2], errors='replace').read()
ok = True
def say(b, msg):
    global ok
    print(("  [ok] " if b else "  [BAD] ") + msg)
    ok = ok and b

say(sys.argv[3] == "0" and sys.argv[4] == "0", "both processes exit rc 0 (host=%s client=%s)" % (sys.argv[3], sys.argv[4]))

drops = [l for l in (dh + dc).splitlines() if "NET: dropping" in l and "tile ordinal" not in l]
say(len(drops) == 0, "zero non-tile parse drops (tile-ordinal fallbacks %d, designed D1074)"
    % len([l for l in (dh + dc).splitlines() if "NET: dropping tile ordinal" in l]))
say("NETBTN" in dc, "the NETBTN probe logged on the client")

hresp = [int(re.search(r"f=(\d+)", l).group(1)) for l in dh.splitlines() if "RSP-RESPAWN side=H wire=1" in l]
cresp = [int(re.search(r"f=(\d+)", l).group(1)) for l in dc.splitlines() if "RSP-RESPAWN side=C wire=1" in l]
say(len(hresp) >= 1 and len(cresp) >= 1, "the client seat respawned on both clocks (host f=%s, client f=%s)" % (hresp, cresp))

hlast = max([int(re.search(r" f=(\d+) ", l).group(1)) for l in dh.splitlines() if "NETTRACE side=H wire=1" in l] or [0])
say(hresp and hlast > hresp[0] + 300, "the host observed the stage to f=%d (>= 300 past its own respawn f=%s)" % (hlast, hresp[0] if hresp else "-"))

if hresp:
    hrows = [l for l in dh.splitlines() if "NETTRACE side=H wire=1" in l]
    f_of = lambda l: int(re.search(r" f=(\d+) ", l).group(1))
    hpost = [l for l in hrows if f_of(l) > hresp[0]]
    rx = [int(re.search(r"moverx=(\d+)", l).group(1)) for l in hpost if "moverx" in l]
    span = (f_of(hpost[-1]) - f_of(hpost[0])) if len(hpost) >= 2 else 0
    rate = (rx[-1] - rx[0]) / span if len(rx) >= 2 and span else 0.0
    say(len(rx) >= 10 and rate > 0.8,
        "host: client MOVEs keep arriving post-respawn (moverx %d -> %d over %d frames, %.2f/frame)" % (rx[0] if rx else -1, rx[-1] if rx else -1, span, rate))
    pos = [re.search(r"pos=([^ ]+)", l).group(1) for l in hpost if "pos=" in l]
    say(len(set(pos)) > 10, "host: client body position advances post-respawn (distinct=%d)" % len(set(pos)))

rows = {}
for l in dc.splitlines():
    if "NETBTN" in l:
        rows[int(re.search(r"f=(\d+)", l).group(1))] = l
fields = lambda f: dict(re.findall(r"(\w+)=([^ ]+)", rows[f]))
# Keyboard focus: DIAGNOSTIC ONLY, never asserted. In the harness context
# the client window is not always granted focus (it opens behind the agent
# terminal), and the demo override runs regardless of focus -- so kf here
# says nothing about the input pipeline. The probe's job in a MANUAL run
# is to log kf/mf through the death+respawn window so a frozen session can
# be discriminated: kf=0/mf=0 during the freeze -> window focus (a port
# QoL/input issue, separate lane); kf=1 with btn=0 and a static yaw while
# the client keyboard is used -> an input-path bug (inputUpdate/
# inputComputePad). The button/yaw/MOVE/body assertions below are the
# post-respawn gate.
pre = [f for f in rows if cresp and f <= cresp[0]]
post = [f for f in rows if cresp and f > cresp[0]]
print("  [info] client kf pre/post-respawn: %s / %s (diagnostic only)" %
      (sorted({fields(f)["kf"] for f in pre}), sorted({fields(f)["kf"] for f in post})))
say(len(post) >= 5 and all(int(fields(f)["btn"], 16) != 0 for f in post),
    "client: MOVE buttons nonzero on every NETBTN sample post-respawn (n=%d)" % len(post))
yaws = {fields(f)["yaw"] for f in post}
say(len(post) >= 5 and len(yaws) > 3, "client: camera yaw changes post-respawn (distinct=%d)" % len(yaws))

print("D1082_PROBE_OK=1" if ok else "D1082_PROBE_OK=0")
sys.exit(0 if ok else 1)
EOF
