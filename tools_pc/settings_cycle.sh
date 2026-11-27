#!/usr/bin/env bash
# settings_cycle.sh -- settings regression test (D963). Boots one solo level,
# lets the game walk every F10 value row through the real overlay path
# (GE_SETTINGSCYCLE, port/src/optionsoverlay.c), then checks the log with
# settings_cycle_report.py: every row changes and is restored, live video keys
# reach the render thread, no shader rebuild outside the texture filter, no
# slow frame over the draw budget, no crash, orderly quit.
#
# Runs on a THROWAWAY COPY of the game dir (exe, DLLs, data/) so the cycled
# values and save-file rows never touch your own ge007.ini / ge007.eep.
#
#   settings_cycle.sh [options] [level] [ENV=VAL ...]   (level default 09)
#     --dir DIR        game dir holding the exe + data/ (default: build-pc)
#     --exe NAME       binary inside DIR (default: ge007.x86_64[.exe])
#     --stepms N       ms between steps (default 100)
#     --window         also cycle the fullscreen rows (takes over the screen)
#     --budget-ms N    slow-frame draw budget (default 50)
#     --keep           keep the work dir (default: removed on PASS)
#     --shots          D1192: screenshot each row's start (x2, motion control)
#                      and every step in a 960x540 window, then report which
#                      rows visibly change the picture (settings_cycle_visual.py);
#                      step default 150 ms; the work dir is kept; the world is
#                      held still while it runs
#     --python PY      interpreter used for the report AND the shot comparison
#                      (default: the first of python/python3/py that actually
#                      runs; the shot comparison additionally needs numpy + Pillow)
#     --chaos SEED,N   D1192: N random adjustments (random row, direction and
#                      interval) instead of the ordered walk; every touched row
#                      is restored and checked; same SEED = same sequence
# Exit 0 = PASS, 1 = FAIL, 2 = setup error. Results + log in <work>/.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
DIR=$HERE/../build-pc; EXE=; STEPMS=; WINDOW=0; BUDGET=50; KEEP=0; LVL=09; XENV=(); SHOTS=0; CHAOS=; VPY=
while [ $# -gt 0 ]; do
    case $1 in
        --dir) DIR=$2; shift 2;;
        --exe) EXE=$2; shift 2;;
        --stepms) STEPMS=$2; shift 2;;
        --window) WINDOW=1; shift;;
        --budget-ms) BUDGET=$2; shift 2;;
        --keep) KEEP=1; shift;;
        --shots) SHOTS=1; KEEP=1; shift;;
        --chaos) CHAOS=$2; shift 2;;
        --python) VPY=$2; shift 2;;

        -h|--help) sed -n '2,30p' "$0"; exit 0;;
        *=*) XENV+=("$1"); shift;;
        *) LVL=$1; shift;;
    esac
done
[ -n "$STEPMS" ] || { [ "$SHOTS" = 1 ] && STEPMS=150 || STEPMS=100; }
[ -d "$DIR/data" ] || { echo "no data/ in $DIR"; exit 2; }
if [ -z "$EXE" ]; then
    for c in ge007.x86_64.exe ge007.x86_64 ge007.aarch64 ge007.arm64; do [ -f "$DIR/$c" ] && { EXE=$c; break; }; done
fi
[ -n "$EXE" ] && [ -f "$DIR/$EXE" ] || { echo "no game binary in $DIR"; exit 2; }

# D1231 §4: the report step needs a REAL interpreter. `command -v python3` happily
# resolves the Microsoft Store execution alias on a Windows box, which answers
# "Python was not found" and exits 49 -- after the whole walk has run, so a PASS is
# computed and never recorded. Probe with --version instead, and let --python name
# the interpreter for both steps.
is_python() { "$1" --version 2>&1 | head -1 | grep -qi '^Python [0-9]'; }
PY=""
if [ -n "${VPY:-}" ]; then
    command -v "$VPY" >/dev/null 2>&1 && is_python "$VPY" && PY=$VPY
fi
if [ -z "$PY" ]; then
    for c in python python3 py python3.12 python3.13 python3.14; do
        command -v "$c" >/dev/null 2>&1 && is_python "$c" && { PY=$c; break; }
    done
fi
[ -n "$PY" ] || { echo "settings_cycle: no real python interpreter found (a Store/venv stub does not count; name one with --python)"; exit 2; }


WORK=$(mktemp -d "${TMPDIR:-/tmp}/ge007-setcycle.XXXXXX") || exit 2
cp "$DIR/$EXE" "$WORK/" || exit 2
for f in "$DIR"/*.dll "$DIR"/*.so* "$DIR"/*.dylib; do [ -f "$f" ] && cp "$f" "$WORK/"; done
mkdir -p "$WORK/data"
# The game data (ROM, sidecars, ini, save), without old logs.
( cd "$DIR/data" && for f in *; do
      case $f in *.log) continue;; esac
      cp -r "$f" "$WORK/data/"
  done )

if [ "$SHOTS" = 1 ]; then
    # Windowed and small: a 4K capture per step would be GBs and stall every frame.
    sed -i -E 's/^Fullscreen = .*/Fullscreen = 0/; s/^Width = .*/Width = 960/; s/^Height = .*/Height = 540/' "$WORK/data/ge007.ini"
    mkdir -p "$WORK/shots"
fi
ENVS=(GE_SETTINGSCYCLE=12000 "GE_SETTINGSCYCLE_STEPMS=$STEPMS" GE_SETTINGSCYCLE_QUIT=1
      GE_QUITFRAME=36000)   # 10 min backstop; the walk quits itself when done
[ "$WINDOW" = 1 ] && ENVS+=(GE_SETTINGSCYCLE_WINDOW=1)
[ "$SHOTS" = 1 ] && ENVS+=(GE_SETTINGSCYCLE_SHOTS=shots)
[ -n "$CHAOS" ] && ENVS+=("GE_SETTINGSCYCLE_CHAOS=$CHAOS")
ENVS+=(${XENV[@]+"${XENV[@]}"})
TMO=(); command -v timeout >/dev/null 2>&1 && TMO=(timeout 700)
echo "settings_cycle: level $LVL, step ${STEPMS} ms, work dir $WORK"
( cd "$WORK" && env "${ENVS[@]}" ${TMO[@]+"${TMO[@]}"} "./$EXE" "-level_$LVL" > stdout.txt 2>&1 )
RC=$?
LOG=$WORK/data/ge007.log
[ -f "$LOG" ] || LOG=$WORK/stdout.txt
echo "game exit $RC"
[ -f "$WORK/ge007.crash.log" ] && { echo "!!! CRASH LOG: $WORK/ge007.crash.log"; KEEP=1; }
"$PY" "$HERE/settings_cycle_report.py" "$LOG" --draw-budget-ms "$BUDGET" | tee "$WORK/report.txt"
RES=${PIPESTATUS[0]}
if [ "$SHOTS" = 1 ]; then
    # The comparison needs numpy + Pillow: take the first python that has both.
    # (an MSYS shell's python3 has neither; --python names one that does)
    [ -n "$VPY" ] || for c in python python3 py; do
        command -v "$c" >/dev/null 2>&1 && "$c" -c "import numpy, PIL" >/dev/null 2>&1 && { VPY=$c; break; }
    done
    [ -n "$VPY" ] || { echo "settings_cycle: no python with numpy + Pillow for the shot comparison"; VPY=$PY; }
    "$VPY" "$HERE/settings_cycle_visual.py" "$LOG" "$WORK" | tee "$WORK/visual.txt"
    [ "${PIPESTATUS[0]}" = 0 ] || RES=1
fi
[ "$RC" != 0 ] && RES=1
if [ "$RES" = 0 ] && [ "$KEEP" = 0 ]; then rm -rf "$WORK"; else echo "kept: $WORK"; fi
exit "$RES"
