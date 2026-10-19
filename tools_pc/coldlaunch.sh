#!/usr/bin/env bash
# coldlaunch.sh -- measure the launch path of a cold start: process spawn ->
# first dumped frame -> how the first seconds of pacing settle. Written for P17
# (launch feels unresponsive until you alt-tab out and back); tooling only, it
# changes nothing in the port.
#
#   coldlaunch.sh [options] [ENV=VAL ...]
#     --dir DIR     the build dir holding the exe (default: ./build-pc)
#     --exe PATH    binary inside --dir (default: ge007.x86_64[.exe])
#     --frames N    dump the first N sim frames (default 120)
#     --secs N      run length in game seconds (default 20)
#     --script S    GE_INPUTSCRIPT string (default '20:START')
#     --pin-fps N   Video.FpsCap = N in the ini (default: none = Auto, i.e. what
#                   a real player gets on this display)
#     --presents    GE_PCDUMP_PRESENTS=1: one file per *present* (frame_N_pK)
#                   instead of one per sim frame - the right granularity when the
#                   interpolated path is live
#     --out DIR     results dir (default scratch/coldlaunch/<stamp>)
#
# Like verify.sh, each run gets its OWN work dir (exe + its DLLs + data/ copy +
# ini), so the repo's data/ and a live build dir are never touched. Timing comes
# from the ppm dump: the game writes ppm/frame_NNNNNN.ppm immediately before each
# swap, so file mtimes are present times (resolution ~1 ms on Windows).
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR=$ROOT/build-pc; EXE=; FRAMES=120; SECS=20; SCRIPT='20:START'; OUT=; PINFPS=; PRES=0; EXTRA=()
while [ $# -gt 0 ]; do
    case $1 in
        --dir) DIR=$2; shift 2;;
        --exe) EXE=$2; shift 2;;
        --frames) FRAMES=$2; shift 2;;
        --secs) SECS=$2; shift 2;;
        --script) SCRIPT=$2; shift 2;;
        --pin-fps) PINFPS=$2; shift 2;;
        --presents) PRES=1; shift;;
        --out) OUT=$2; shift 2;;
        --) shift; while [ $# -gt 0 ]; do EXTRA+=("$1"); shift; done;;
        *=*) EXTRA+=("$1"); shift;;
        *) echo "unknown argument: $1" >&2; exit 2;;
    esac
done
[ -n "$EXE" ] || EXE=ge007.x86_64.exe
[ -f "$DIR/$EXE" ] || { echo "error: exe not found: $DIR/$EXE" >&2; exit 2; }
CANON_EEP="$ROOT/tools_pc/golden/ge007.eep"
ROMID="${GE_ROMID:-$(sed -n 's/^ROMID:[A-Za-z]*=//p' "$DIR/CMakeCache.txt" 2>/dev/null | head -n1)}"
ROMID="${ROMID:-ntsc-final}"
for need in "ge007.$ROMID.z64" "pccg-$ROMID" "pcmodels-$ROMID"; do
    [ -e "$ROOT/data/$need" ] || { echo "error: $ROOT/data/$need missing (region $ROMID)" >&2; exit 2; }
done
[ -f "$CANON_EEP" ] || { echo "error: canonical golden save missing: $CANON_EEP (D529)" >&2; exit 2; }

OUT=${OUT:-$ROOT/scratch/coldlaunch/$(date +%Y%m%d-%H%M%S)}
mkdir -p "$OUT" && OUT=$(realpath "$OUT")
WORK="$OUT/work"; mkdir -p "$WORK/data"
rm -rf "$WORK/ppm"   # a reused --out must not carry the previous run's frames
cp "$DIR/$EXE" "$WORK/"
# The port links against SDL2/zlib/libgcc/libwinpthread and finds them next to
# the exe (the build dir has them); a bare exe copy exits 127 with no output.
for d in "$DIR"/*.dll; do [ -f "$d" ] && cp "$d" "$WORK/"; done
cp "$ROOT/data/ge007.$ROMID.z64" "$WORK/data/"
cp -r "$ROOT/data/pccg-$ROMID" "$ROOT/data/pcmodels-$ROMID" "$WORK/data/"
cp "$CANON_EEP" "$WORK/data/ge007.eep"
printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\n' > "$WORK/data/ge007.ini"
[ -n "$PINFPS" ] && printf 'FpsCap = %s\n' "$PINFPS" >> "$WORK/data/ge007.ini"

ENVV=(GE_QUITFRAME=$((SECS * 60)) GE_PCDUMP="1-$FRAMES" GE_INPUTSCRIPT="$SCRIPT" GE_INPUTSCRIPT_MS=1)
[ $PRES = 1 ] && ENVV+=(GE_PCDUMP_PRESENTS=1)
if [ ${#EXTRA[@]} -gt 0 ]; then for e in "${EXTRA[@]}"; do ENVV+=("$e"); done; fi

now_ms() { date +%s%3N; }

cd "$WORK"
T0=$(now_ms)
env "${ENVV[@]}" "./$EXE" -level_09 > "$OUT/stdout.txt" 2>&1 &
PID=$!
FIRST=0
while kill -0 $PID 2>/dev/null; do
    if [ -n "$(ls ppm 2>/dev/null | head -1)" ]; then FIRST=$(now_ms); break; fi
    sleep 0.02
done
wait $PID; RC=$?

python3 - "$OUT" "$T0" "$FIRST" "$RC" "$EXE" <<'PY'
import os, sys, glob
out, t0, first, rc, exe = sys.argv[1:6]
t0 = int(t0); first = int(first); rc = int(rc)
stamps = []
for f in sorted(glob.glob(os.path.join('ppm', 'frame_*.ppm'))):
    base = os.path.basename(f)
    stamps.append((base[6:12], int(os.path.getmtime(f) * 1000)))
md5 = os.popen('md5sum "%s"' % exe).read().split()[0] if os.path.exists(exe) else ''
log = ''
for cand in ('ge007.log', os.path.join('data', 'ge007.log')):
    if os.path.exists(cand):
        log = open(cand, encoding='utf-8', errors='replace').read()
        break
wins = [l for l in log.splitlines() if 'cadence:' in l]
s = ['exe=%s md5=%s' % (exe, md5), 'rc=%d' % rc, 'dumps=%d' % len(stamps)]
if not stamps:
    s.append('no frames dumped (GE_PCDUMP did not fire)')
else:
    def at(n):
        for fr, ms in stamps:
            if int(fr) >= n: return ms - t0
        return None
    gaps = [stamps[i+1][1] - stamps[i][1] for i in range(len(stamps) - 1)]
    big = [(stamps[i][0], stamps[i+1][0], gaps[i]) for i in range(len(gaps)) if gaps[i] > 60]
    jitter = [g for g in gaps if g < 0]
    s.append('spawn -> first dump: %d ms (poll saw it at %d ms)' % (stamps[0][1] - t0, first - t0))
    s.append('spawn -> sim frame 60 (1 s at 60 Hz): %s ms' % (at(60) if at(60) is not None else 'n/a'))
    s.append('spawn -> sim frame 120 (2 s): %s ms' % (at(120) if at(120) is not None else 'n/a'))
    if gaps:
        s.append('gaps between the first %d dumps: min %d ms, median %d ms, max %d ms'
                 % (len(gaps), min(g for g in gaps if g >= 0) if jitter else min(gaps),
                    sorted(gaps)[len(gaps) // 2], max(gaps)))
        if jitter:
            s.append('mtime jitter: %d negative gaps (worst %d ms) - dump files are not always written in name order'
                     % (len(jitter), min(jitter)))
        s.append('gaps over 60 ms: %d' % len(big))
        if big:
            s.append('worst: ' + ', '.join('%s->%s: %d ms' % b for b in sorted(big, key=lambda x: -x[2])[:8]))
    if wins:
        s.append('first cadence window: ' + wins[0][:220])
        if len(wins) > 1:
            s.append('last  cadence window: ' + wins[-1][:220])
    interp = [l for l in log.splitlines() if 'D578 interp start' in l or 'timer pacing' in l]
    if interp:
        s.append('interp/pacing lines: ' + ' | '.join(interp[:3]))
open(os.path.join(out, 'summary.txt'), 'w').write('\n'.join(s) + '\n')
print('\n'.join(s))
PY
echo "results: $OUT"
