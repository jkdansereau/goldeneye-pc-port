#!/usr/bin/env bash
# levelbench.sh -- boot one solo level, run a scripted input pattern, quit
# cleanly, and keep the log + a short summary. Runs on the machine with the
# game (Windows Git Bash/MSYS2, Linux, Steam Deck). For the Deck from the PC
# use tools_pc/deckbench.sh, which copies this script over and runs it.
#
#   levelbench.sh [options] <level-number|name> [ENV=VAL ...]
#     --secs N        run length in game seconds (default 45; GE_QUITFRAME = 60*N)
#     --script NAME   fight (default) | idle | turn | raw:<GE_INPUTSCRIPT string>
#     --exe PATH      game binary (default: ./ge007.x86_64[.exe] in --dir)
#     --dir DIR       game dir holding data/ (default: cwd)
#     --out DIR       results dir (default: <dir>/levelbench/<level>-<time>)
#     --record FILE   human plays (no script); pad input saved to FILE
#     --replay FILE   replay a --record file instead of a script
#                     (both pin GE_RSEED so guards make the same choices)
#                     (also writes FILE.meta: level, secs, seed, binary_md5,
#                     recorded, script=none -- consumed by demobatch.sh)
#     --dump SPEC     pass GE_PCDUMP=SPEC ("lo-hi[:step]"); the ./ppm frames
#                     are moved to <out>/ppm/ after the run
#     --gamescope     wrap in nested `gamescope -r 90 -w 1280 -h 800 -f`
#                     (Deck desktop mode: approximates Game Mode pacing)
#     --repeat N      run the same level N times into <out>/run<k>/ and report
#                     wall clock with dispersion (min / median / p90 / max,
#                     spread, spread%%) instead of a single number (D1145)
#     --baseline FILE append one stamped JSON line per --repeat set to FILE
#                     (path required: the tool carries no default local path);
#                     the line names branch, tip, exe md5 and the D1152 pacing
#                     regime, because a timing baseline without its regime is
#                     not comparable to anything (D1148, D1152)
#                     Baseline fields: level, runs, wall min/median/p90/max,
#                     spread_pct, level_secs, script, tip, branch, exe_md5, and the
#                     pacing regime read from the port's own lines (D578 interp,
#                     D578 cadence, D583 game side, D600 tick lock): refresh Hz, tick
#                     us, present grid us, present ratio (2.00 = a 16.67 ms tick on a
#                     120 Hz panel; 1.00 = the regime D1152 could not reproduce the
#                     goldens in), tick-lock state, host refresh, quitframe, script
#                     sha. --baseline REFUSES to write when the regime cannot be read
#                     or when the host refresh moves inside the repeat set.
#   n and p90     p90 is reported as a percentile only at n >= 5; below n=5 the 90th
#                 percentile IS the maximum, so the tool says max instead of dressing
#                 one sample up as a distribution (D1147 review).
#
# Script timing is wall-clock ms since SDL init (GE_INPUTSCRIPT_MS=1), so
# load-time differences between machines don't shift it. "fight": taps Z
# every 1.5 s for the first 20 s (skips the intro cutscene; fires once in
# play), then 1.2 s Z holds every 4 s, so guards hear shots and start their
# patterns. Z is fire in every control style and harmless in cutscenes.
set -u
SECS=45; SCRIPT=fight; REC=; REP=; EXE=; DIR=$PWD; OUT=; GSCOPE=0; DUMP=
REPEAT=1; BASELINE=
while [ $# -gt 0 ]; do
    case $1 in
        --secs) SECS=$2; shift 2;;
        --script) SCRIPT=$2; shift 2;;
        --exe) EXE=$2; shift 2;;
        --dir) DIR=$2; shift 2;;
        --out) OUT=$2; shift 2;;
        --record) REC=$2; SCRIPT=none; shift 2;;
        --replay) REP=$2; SCRIPT=none; shift 2;;
        --dump) DUMP=$2; shift 2;;
        --gamescope) GSCOPE=1; shift;;
        --repeat) REPEAT=$2; shift 2;;
        --baseline) BASELINE=$2; shift 2;;
        -h|--help) awk 'NR == 1 { next } /^set -u/ { exit } { print }' "$0"; exit 0;;
        *) break;;
    esac
done
[ $# -ge 1 ] || { echo "usage: $0 [options] <level> [ENV=VAL ...]" >&2; exit 2; }
LVL=$1; shift
# D1240: the ENV=VAL tail belongs to the SCRIPT, but the run body lives in the
# run_once() FUNCTION, where "$@" is the function's own two arguments. Every caller
# env pair was therefore silently dropped: the summary printed "extra env:" empty,
# and an A/B meant to compare GE_LOGSYNC=1 against the async logger ran the same
# default configuration twice. Capture the tail once, globally, and read it by name.
CALLER_ENV=("$@")
# D957 R16: stock macOS ships neither md5sum nor timeout. Fall back to md5 /
# shasum, and to gtimeout or no wrapper (GE_QUITFRAME still ends the run).
_md5() {
    if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | cut -c1-8
    elif command -v md5 >/dev/null 2>&1; then md5 -q "$1" | cut -c1-8
    else shasum "$1" | cut -c1-8; fi
}

# D1152/D1154: the refresh the HOST is driving, probed from the platform (same
# probe family as tools_pc/verify.sh display_refresh_hz). A timing baseline that
# does not name its pacing regime is not comparable to anything, so the regime is
# recorded from two sides: what the host is driving and what the run actually
# presented. Probe failure reads "unknown" and never fails a bench by itself, but
# a --baseline write is refused when the regime is unknown. No machine paths.
case $(uname -s) in MINGW*|MSYS*|CYGWIN*) LB_PLATFORM=win ;; *) LB_PLATFORM=other ;; esac
_sha() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -c1-12
    elif command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | cut -c1-12
    else _md5 "$1"; fi
}
json_array() { local o=""; for x in $1; do o="$o\"$x\","; done; printf "%s" "${o%,}"; }
HOST_REFRESH_CACHE=unset
host_refresh_hz() {
    [ "$HOST_REFRESH_CACHE" = unset ] || { printf "%s" "$HOST_REFRESH_CACHE"; return; }
    local v=""
    if [ "$LB_PLATFORM" = win ] && command -v powershell >/dev/null 2>&1; then
        v=$(powershell -NoProfile -Command 'Get-CimInstance Win32_VideoController | ForEach-Object { $_.CurrentRefreshRate }' 2>/dev/null | tr -d '\r' | grep -E '^[0-9]+$' | sort -n | tail -1)
    elif command -v xrandr >/dev/null 2>&1; then
        v=$(xrandr 2>/dev/null | sed -n 's/.* refresh \([0-9][0-9]*\)\.[0-9].*/\1/p' | sort -n | tail -1)
    fi
    [ -n "$v" ] || v="unknown"
    HOST_REFRESH_CACHE=$v
    printf "%s" "$v"
}
TMO=()
if command -v timeout >/dev/null 2>&1; then TMO=(timeout $((SECS + 90)))
elif command -v gtimeout >/dev/null 2>&1; then TMO=(gtimeout $((SECS + 90))); fi
# D957 R16: bash 3.2 (stock macOS) has no ${var,,}; tr is portable.
case $(printf '%s' "$LVL" | tr '[:upper:]' '[:lower:]') in
    dam) LVL=33;; facility) LVL=34;; runway) LVL=35;; surface1) LVL=36;;
    bunker1) LVL=09;; silo) LVL=20;; frigate) LVL=26;; surface2) LVL=43;;
    bunker2) LVL=27;; statue) LVL=22;; archives) LVL=24;; streets) LVL=29;;
    depot) LVL=30;; train) LVL=25;; jungle) LVL=37;; control) LVL=23;;
    caverns) LVL=39;; cradle) LVL=41;; aztec) LVL=28;; egypt) LVL=32;; cuba) LVL=54;;
esac
# D1154: bunker1/bunker2 map to the game's own zero-padded ids (09, 27) so the CLI
# arg reads -level_09 like verify.sh writes it — but 09 is not a JSON number, so every
# bunker1 record this tool ever wrote was unparseable ("level":09). Keep the padded id
# for the CLI and emit a plain number in the JSON.
LVLJ=${LVL#0}
cd "$DIR" || exit 2
if [ -z "$EXE" ]; then
    for c in ./ge007.x86_64 ./ge007.x86_64.exe; do [ -x "$c" ] && EXE=$c && break; done
fi
[ -n "$EXE" ] || { echo "no game binary in $DIR (use --exe)" >&2; exit 2; }
END=$((SECS * 1000))

gen_script() {
    local s= t
    case $SCRIPT in
        none) ;;
        idle) s="1000:SNONE";;
        fight|turn)
            for ((t = 4000; t < 20000 && t < END; t += 1500)); do s+="$t:Z;"; done
            for ((t = 20000; t < END; t += 4000)); do
                s+="$t:ZHOLD;$((t + 1200)):ZREL;"
                if [ "$SCRIPT" = turn ]; then   # sweep the view between bursts
                    s+="$((t + 1500)):SLEFT;$((t + 2300)):SRIGHT;$((t + 3100)):SNONE;"
                fi
            done;;
        raw:*) s=${SCRIPT#raw:};;
        *) echo "unknown --script $SCRIPT" >&2; exit 2;;
    esac
    printf '%s' "${s%;}"
}
INPUT=$(gen_script)

[ -n "$OUT" ] || OUT="levelbench/L$LVL-$(date +%Y%m%d-%H%M%S)"
case "$REPEAT" in (*[!0-9]*|'') echo "--repeat wants a positive integer" >&2; exit 2;; esac
[ "$REPEAT" -ge 1 ] || { echo "--repeat wants a positive integer" >&2; exit 2; }
OUTBASE="$OUT"

tip=$(git -C "$DIR" rev-parse --short HEAD 2>/dev/null || echo unknown)
branch=$(git -C "$DIR" rev-parse --abbrev-ref HEAD 2>/dev/null || echo unknown)

# run_once <rundir> — the whole boot/script/evidence sequence for one run.
# Globals read: LVL SECS SCRIPT EXE GSCOPE DUMP REC REP TMO CMD END IENV BASELINE
# Globals written: RUN_OUT RUN_RC RUN_MAXFRAME RUN_SLOW RUN_ERR RUN_WALL RUN_REFRESH RUN_TICK RUN_CRASH
run_once() {
  RUN_OUT=$1; RUN_BASE=$2
  # D1154: shift the harness's own two positional args off before the body uses
  # "$@" for the CALLER's extra ENV=VAL pairs. Without the shift, env receives the
  # run directories as the command and the game never launches (wall 0, no log,
  # no pacing regime) -- which is how every --repeat number in this tool came out
  # empty before the fix.
  shift 2
  mkdir -p "$RUN_OUT"
  # The game writes $S/ge007.log next to ge007.ini; find it after the run by mtime.
  STAMP="$RUN_OUT/.start"; : > "$STAMP"

CMD=("$EXE" "-level_$LVL")
if [ "$GSCOPE" = 1 ]; then
    CMD=(gamescope -r 90 -w 1280 -h 800 -W 1280 -H 800 -f -- "${CMD[@]}")
fi
{
    echo "level=$LVL secs=$SECS script=$SCRIPT gamescope=$GSCOPE exe=$EXE"
    echo "binary md5=$(_md5 "$EXE")"
    echo "extra env: ${CALLER_ENV[*]:-}"
    echo "GE_INPUTSCRIPT=$INPUT"
    echo "branch=$branch tip=$tip"
} > "$RUN_OUT/run.txt"

IENV=(GE_INPUTSCRIPT_MS=1 "GE_INPUTSCRIPT=$INPUT")
# An explicit GE_INPUTSCRIPT_MS in the caller's ENV=VAL tail wins over this default
# (D1143). The golden gates (verify.sh) script on SIM frames; silently converting a
# queued Deck job to wall-clock-ms timing presses the same script at a different
# moment, which then reads as a cross-platform rendering delta when it is a harness
# difference. The effective value is recorded in run.txt so a comparison is never
# ambiguous about which timing mode produced a frame.
for _kv in ${CALLER_ENV[@]+"${CALLER_ENV[@]}"}; do
    case $_kv in
        GE_INPUTSCRIPT_MS=*) IENV=("GE_INPUTSCRIPT=$INPUT"); break;;
    esac
done
[ "$SCRIPT" = none ] && IENV=("GE_RSEED=${GE_RSEED:-0123456789abcdef}")
{ echo "input env (effective): ${IENV[*]}"; echo "caller env tail: ${CALLER_ENV[*]:-}"; } >> "$RUN_OUT/run.txt"
[ -n "$REC" ] && IENV+=("GE_INPUTRECORD=$REC")
[ -n "$REP" ] && IENV+=("GE_INPUTREPLAY=$REP")
if [ -n "$REC" ]; then
    {
        echo "level=$LVL"
        echo "secs=$SECS"
        echo "seed=${GE_RSEED:-0123456789abcdef}"
        echo "binary_md5=$(_md5 "$EXE")"
        echo "recorded=$(date +%Y-%m-%dT%H:%M:%S)"
        echo "script=none"
    } > "$REC.meta"
fi
if [ -n "$DUMP" ]; then
    IENV+=("GE_PCDUMP=$DUMP")
    mkdir -p ppm; rm -f ppm/frame_*.ppm
fi
echo "input env: ${IENV[*]}" >> "$RUN_OUT/run.txt"
T0=$(date +%s)
env GE_QUITFRAME=$((SECS * 60)) "${IENV[@]}" ${CALLER_ENV[@]+"${CALLER_ENV[@]}"} \
    ${TMO[@]+"${TMO[@]}"} "${CMD[@]}" > "$RUN_OUT/stdout.txt" 2>&1
RUN_RC=$?
RUN_WALL=$(( $(date +%s) - T0 ))
echo "exit=$RUN_RC wall_s=$RUN_WALL" >> "$RUN_OUT/run.txt"

  LOG=$(find . -maxdepth 3 -name ge007.log -newer "$STAMP" 2>/dev/null | head -1)
  [ -z "$LOG" ] && [ -f "${XDG_DATA_HOME:-$HOME/.local/share}/ge007/ge007.log" ] &&
      LOG="${XDG_DATA_HOME:-$HOME/.local/share}/ge007/ge007.log"
  [ -n "$LOG" ] && cp "$LOG" "$RUN_OUT/ge007.log"
  for f in ge007.crash.log; do [ -f "$f" ] && [ "$f" -nt "$STAMP" ] && cp "$f" "$RUN_OUT/"; done
  rm -f "$STAMP"
  if [ -n "$DUMP" ]; then
      mkdir -p "$RUN_OUT/ppm"
      for f in ppm/frame_*.ppm; do [ -e "$f" ] && mv "$f" "$RUN_OUT/ppm/"; done
  fi

  L="$RUN_OUT/ge007.log"; [ -f "$L" ] || L="$RUN_OUT/stdout.txt"
# D1148: the game's log FILE can lag its own stdout. On macOS the closing INFO
# block ("video: quit requested (GE_QUITFRAME)", "video: exiting") is in stdout but
# absent from data/ge007.log, so judging the quit tell from the log alone reports a
# clean quit as a hang. Judge and grep the union: the game's own line is the tell.
  EV="$RUN_OUT/evidence.txt"; cat "$L" "$RUN_OUT/stdout.txt" > "$EV" 2>/dev/null; L="$EV"
{
    cat "$RUN_OUT/run.txt"
    echo "--- exit: $(grep -m1 -E 'quit requested|video: exiting' "$L" || echo 'no clean quit line')"
    [ -f "$RUN_OUT/ge007.crash.log" ] && echo "!!! CRASH LOG PRESENT"
    echo "--- D578 cadence (one per ~10 s)"
    grep -E 'D578 cadence' "$L" | sed 's/^.*D578 cadence/cadence/'
    echo "--- D583 decisions"
    grep -E 'D583 decisions' "$L" | sed 's/^.*D583 decisions/decisions/' | tail -5
    n=$(grep -c 'D583 SLOW' "$L")
    echo "--- D583 SLOW frames: $n (worst 8 by draw time)"
    grep 'D583 SLOW' "$L" | awk '{ for (i = 1; i <= NF; i++) if ($i == "draw") { print $(i+1), $0; break } }' |
        sort -rn | head -8 | cut -d' ' -f2- | sed 's/^.*D583 SLOW/SLOW/'
    echo "--- D578 interp (last window: presents/s, target, refresh, swap, vblank, frames, exact%%)"
    grep -E 'D578 interp:' "$L" | tail -1 | sed 's/^.*D578 interp/interp/'
    echo "--- D583 game side (last window: work / blocked / pickup cost)"
    grep -E 'D583 game side' "$L" | tail -1 | sed 's/^.*D583 game side/game side/'
} > "$RUN_OUT/summary.txt"

  # One-line metrics from what this harness actually produces: captured frames when
  # --dump was asked for, the game's own D583/D600 lines, and wall clock. Frame
  # counts are NOT inferred from a log line the game does not print.
  RUN_FRAMES=unknown
  [ -n "$DUMP" ] && RUN_FRAMES=$(ls "$RUN_OUT/ppm"/frame_*.ppm 2>/dev/null | wc -l | tr -d ' ')
  RUN_SLOW=$(grep -c 'D583 SLOW' "$RUN_OUT/evidence.txt" 2>/dev/null)
  RUN_ERR=$(grep -c 'ERROR' "$RUN_OUT/evidence.txt" 2>/dev/null)
  # D1154: the regime fields come from the lines the port ACTUALLY prints. There
  # is no GE600 print anywhere in port/ (grep it: 0 hits) — a regime regex that
  # matches nothing writes a baseline that silently lacks the regime, which is the
  # D1152 requirement defeated by a typo. Emit sites: D578 interp
  # (port/src/libultra.c:2226), D578 cadence (:2232), D583 game side (:2243), D600
  # tick lock (:1705-:1811). The interp line is printed only on the interpolation
  # path, so when it is absent the regime is labelled inferred, never exact.
  EVF="$RUN_OUT/evidence.txt"
  RUN_INTERP=$(grep 'D578 interp:' "$EVF" 2>/dev/null | tail -1)
  RUN_CAD=$(grep 'D578 cadence:' "$EVF" 2>/dev/null | tail -1)
  RUN_GSIDE=$(grep 'D583 game side:' "$EVF" 2>/dev/null | tail -1)
  RUN_REFRESH=$(printf "%s" "$RUN_INTERP" | sed -nE 's/.*refresh ([0-9]+) Hz.*/\1/p')
  RUN_SWAP=$(printf "%s" "$RUN_INTERP" | sed -nE 's/.*swap interval ([0-9]+).*/\1/p')
  RUN_EXACT=$(printf "%s" "$RUN_INTERP" | sed -nE 's/.*([0-9]+)% exact.*/\1/p')
  RUN_TICK=$(printf "%s" "$RUN_CAD" | sed -nE 's/.*tick ([0-9]+) us.*/\1/p')
  RUN_GRID=$(printf "%s" "$RUN_CAD" | sed -nE 's/.*grid ([0-9.]+) us.*/\1/p')
  RUN_PMAX=$(printf "%s" "$RUN_CAD" | sed -nE 's/.*present avg [0-9]+ max ([0-9]+) us.*/\1/p')
  RUN_PLONG=$(printf "%s" "$RUN_CAD" | sed -nE 's/.* ([0-9]+) over half a refresh.*/\1/p')
  RUN_WORK=$(printf "%s" "$RUN_GSIDE" | sed -nE 's/.*work avg ([0-9]+) max ([0-9]+) us.*/\1 \2/p')
  # Fallback tells the port prints UNCONDITIONALLY, so a short run or a config where
  # the 10 s interp stats window never fires still names its regime (D1147 review:
  # D578 interp exists only on the interpolation path, so the parser must degrade to
  # the grid-derived ratio and label the regime inferred, never call it exact):
  #   "video: pacing: ... effective cap 60 == 60 Hz sim, Video.FpsCap 60, VSync 1"
  #   "D600: ... (refresh 120 Hz x tick 16666 us = 2.00 refresh periods per frame,
  #               swap interval 1)"   <- refresh, tick AND the ratio in one line
  PAC=$(grep -m1 'video: pacing:' "$EVF" 2>/dev/null)
  D600L=$(grep -m1 'refresh [0-9][0-9]* Hz x tick [0-9][0-9]* us' "$EVF" 2>/dev/null)
  [ -n "$RUN_REFRESH" ] || RUN_REFRESH=$(printf "%s" "$D600L" | sed -nE 's/.*refresh ([0-9]+) Hz x tick.*/\1/p')
  [ -n "$RUN_TICK" ] || RUN_TICK=$(printf "%s" "$D600L" | sed -nE 's/.* x tick ([0-9]+) us.*/\1/p')
  [ -n "${RUN_RATIO:-}" ] || RUN_RATIO=$(printf "%s" "$D600L" | sed -nE 's/.* = ([0-9.]+) refresh periods per frame.*/\1/p')
  [ -n "$RUN_SWAP" ] || RUN_SWAP=$(printf "%s" "$D600L" | sed -nE 's/.*swap interval ([0-9]+).*/\1/p')
  [ -n "$RUN_GRID" ] || RUN_GRID=$(awk -v r="${RUN_REFRESH:-0}" 'BEGIN{ if (r+0 > 0) printf "%.1f", 1000000/r }')
  RUN_CAP=$(printf "%s" "$PAC" | sed -nE 's/.*Video\.FpsCap ([0-9]+).*/\1/p')
  RUN_VSYNC=$(printf "%s" "$PAC" | sed -nE 's/.*VSync ([0-9]+).*/\1/p')
  RUN_TICKLOCK=armed
  RUN_RATIO=
  grep -q 'D600: tick lock not converging' "$EVF" 2>/dev/null && RUN_TICKLOCK=guard-fired
  grep -q 'D600: tick lock disabled for the session' "$EVF" 2>/dev/null && RUN_TICKLOCK=lock-disabled
  # present ratio = tick periods per present-grid period: 2.00 on a 120 Hz panel at
  # a 16.67 ms tick; 1.00 is the regime D1152 could not reproduce the goldens in.
  # Prefer the D578 cadence grid; fall back to the ratio the D600 guard prints.
  [ -n "$RUN_RATIO" ] || RUN_RATIO=$(awk -v t="${RUN_TICK:-0}" -v g="${RUN_GRID:-0}" 'BEGIN{ if (g+0 > 0) printf "%.2f", t/g; else printf "unknown" }')
  # exact ONLY when the port's own pacing stats printed. A regime reconstructed from
  # the D600/pacing lines is inferred, which is a different confidence, and a baseline
  # reader has to be able to tell them apart.
  if [ -n "$RUN_CAD" ] || [ -n "$RUN_INTERP" ]; then RUN_REGIME=exact
  elif [ -n "$RUN_GRID" ] || [ -n "$RUN_TICK" ]; then RUN_REGIME=inferred
  else RUN_REGIME=unknown; fi
  echo "pacing regime=$RUN_REGIME host=$(host_refresh_hz)Hz refresh=${RUN_REFRESH:-?}Hz tick=${RUN_TICK:-?}us grid=${RUN_GRID:-?}us present_ratio=$RUN_RATIO ticklock=$RUN_TICKLOCK swap_interval=${RUN_SWAP:-?} fpscap=${RUN_CAP:-?} vsync=${RUN_VSYNC:-?} present_max=${RUN_PMAX:-?}us over_half_a_refresh=${RUN_PLONG:-?} exact=${RUN_EXACT:-none}% game_work=${RUN_WORK:-?}us quitframe=$((SECS * 60))" >> "$RUN_OUT/run.txt"
  RUN_CRASH=no; [ -f "$RUN_OUT/ge007.crash.log" ] && RUN_CRASH=yes
}

if [ "$REPEAT" = 1 ]; then
    run_once "$OUT" "$OUT"
    cat "$OUT/summary.txt"
    echo "results: $OUT"
    exit 0
fi

# --- --repeat: N runs, dispersion from wall clock, one stamped JSON line -------
# D1154: the pacing regime is captured per run, and the whole set is called
# incomparable if the regime moves inside it (D1152: a panel that changed mode
# mid-sweep flipped 10 of 21 rows on an unchanged binary).
WALLS=; SLOW=; ERR=; FRAMES=; REGIME=; RATIO=; TICKLOCK=; PMAX=; PLONG=; EXACT=; GRID=; REFS=; TICKV=
HOST0=$(host_refresh_hz)
T0ALL=$(date +%s)
for k in $(seq 1 "$REPEAT"); do
    OUT="$OUTBASE/run$k"
    echo "=== run $k/$REPEAT : level $LVL, $SECS game seconds ==="
    run_once "$OUT" "$OUTBASE"
    cat "$OUT/summary.txt"
    WALLS="$WALLS $RUN_WALL"
    SLOW="$SLOW $RUN_SLOW"
    ERR="$ERR $RUN_ERR"
    FRAMES="$FRAMES $RUN_FRAMES"
    REGIME="$REGIME $RUN_REGIME"
    RATIO="$RATIO $RUN_RATIO"
    TICKLOCK="$TICKLOCK $RUN_TICKLOCK"
    PMAX="$PMAX ${RUN_PMAX:-unknown}"
    PLONG="$PLONG ${RUN_PLONG:-unknown}"
    EXACT="$EXACT ${RUN_EXACT:-none}"
    GRID="$GRID ${RUN_GRID:-unknown}"
    REFS="$REFS ${RUN_REFRESH:-unknown}"
    TICKV="$TICKV ${RUN_TICK:-unknown}"
done
OUT="$OUTBASE"
# Re-probe the host refresh at the END of the set: a panel changing mode mid-run is
# exactly how the 14:48 16/21 sweep became a 17:48 11/25 sweep with the same binary
# and the same seeds (D1152). A set that spans two regimes is not a measurement.
HOST_REFRESH_CACHE=unset; HOST1=$(host_refresh_hz)
REG_SET=$(printf '%s\n' $REGIME | sort -u | tr '\n' '/')
RAT_SET=$(printf '%s\n' $RATIO | sort -u | tr '\n' '/')
TCK_SET=$(printf '%s\n' $TICKLOCK | sort -u | tr '\n' '/')
REG_STABLE=stable
[ "$HOST0" = "$HOST1" ] || REG_STABLE=moved
[ "$REG_STABLE" = moved ] && echo "!!! host display refresh moved $HOST0 -> $HOST1 Hz inside this bench set: the set is not comparable to any baseline (D1152)" >&2
case $REG_SET in exact/|inferred/) : ;; *) echo "note: mixed pacing regimes in the set ($REG_SET): the dispersion below is regime noise, not cost noise" >&2 ;; esac
# Serialize a set as one scalar for the JSON readers: a single-member set should
# read as "inferred", not "inferred/" (the separator is only for mixed sets).
REG_SET=${REG_SET%/}; TCK_SET=${TCK_SET%/}; RAT_SET=${RAT_SET%/}
BENCH="$OUT/bench.json"
FJSON=; for f in $FRAMES; do FJSON="$FJSON\"$f\","; done
{
    printf '{"level":%s,"level_secs":%d,"quitframe":%d,"script":"%s","script_sha":"%s","tip":"%s","branch":"%s","exe_md5":"%s","host_refresh_hz":"%s","pacing_regime":"%s","pacing_regime_stability":"%s","ticklock":"%s","present_ratio":"%s","grid_us":[%s],"present_max_us":[%s],"present_over_half":[%s],"exact_pct":[%s],"pacing_refresh":[%s],"pacing_tick":[%s],"runs":%d,"frames_per_run":[%s],"wall_s":[%s],"d583_slow":[%s],"error_hits":[%s],"wall_total_s":%d,"results_dir":"%s"}' \
        "$LVLJ" "$SECS" "$((SECS * 60))" "$SCRIPT" "$(_sha "$0")" "$tip" "$branch" "$(_md5 "$EXE")" \
        "${HOST1}" "$REG_SET" "$REG_STABLE" "$TCK_SET" "$RAT_SET" \
        "$(json_array "$GRID")" "$(json_array "$PMAX")" "$(json_array "$PLONG")" "$(json_array "$EXACT")" \
        "$(json_array "$REFS")" "$(json_array "$TICKV")" \
        "$REPEAT" "${FJSON%,}" "$(echo $WALLS | tr ' ' ',')" "$(echo $SLOW | tr ' ' ',')" "$(echo $ERR | tr ' ' ',')" \
        "$(( $(date +%s) - T0ALL ))" "$OUT"
    echo
} > "$BENCH"

# Order statistics in awk over sort -n output: no gawk-only asort, no bash-4 features.
STATS=$(printf '%s\n' $WALLS | sort -n | awk '
    { v[NR] = $1 } END {
        n = NR; min = v[1]; max = v[n]
        med = (n % 2) ? v[(n + 1) / 2] : (v[n / 2] + v[n / 2 + 1]) / 2
        # D1154: at n < 5 the 90th percentile IS the maximum, so below n=5 there
        # is no distribution to report; the line says max and names n.
        p90 = (n >= 5) ? v[int(0.9 * n + 0.5)] : v[n]
        # med can be 0 when a run produced no wall time (a failed launch); guard
        # the ratio instead of letting awk die mid-line.
        printf "min=%.1f median=%.1f p90=%.1f max=%.1f spread=%.1f spread_pct=%.1f\n", min, med, p90, max, max - min, (max - min) * 100 / (med > 0 ? med : 1)
    }')
tot_slow=0; for x in $SLOW; do tot_slow=$((tot_slow + x)); done
tot_err=0; for x in $ERR; do tot_err=$((tot_err + x)); done
echo "=== dispersion over $REPEAT runs: $STATS (D583 SLOW total=$tot_slow, ERROR hits total=$tot_err) ==="

if [ -n "$BASELINE" ]; then
    # D1154: refuse rather than write a line a comparison could not key on. The
    # D1152 requirement is "the baseline names the regime"; a silent empty field is
    # that requirement defeated by a typo, and a set that spans two regimes is not a
    # measurement at all.
    if [ "$REG_SET" = "unknown" ]; then
        echo "HARNESS ERROR: no pacing regime in these run logs (no D578 interp/cadence stats and no D600 refresh x tick tell) — refusing to append a baseline without a regime (D1152)" >&2
        exit 2
    fi
    if [ "$REG_STABLE" = moved ]; then
        echo "HARNESS ERROR: host display refresh moved $HOST0 -> $HOST1 Hz inside the set — refusing to append a baseline that spans two pacing regimes (D1152)" >&2
        exit 2
    fi
    mkdir -p "$(dirname "$BASELINE")" 2>/dev/null
    printf '%s\n' $WALLS | sort -n | awk -v lvl="$LVLJ" -v tip="$tip" -v br="$branch" -v md5="$(_md5 "$EXE")" \
        -v ref="$(json_array "$REFS")" -v tick="$(json_array "$TICKV")" -v secs="$SECS" -v sc="$SCRIPT" -v hf="$HOST1" -v reg="$REG_SET" -v tck="$TCK_SET" -v rat="$RAT_SET" -v stable="$REG_STABLE" -v quitf="$((SECS * 60))" -v ssha="$(_sha "$0")" -v pmax="$(json_array "$PMAX")" -v garr="$(json_array "$GRID")" -v larr="$(json_array "$PLONG")" '
        { v[NR] = $1 } END {
            n = NR; min = v[1]; max = v[n]
            med = (n % 2) ? v[(n + 1) / 2] : (v[n / 2] + v[n / 2 + 1]) / 2
            p90 = (n >= 5) ? v[int(0.9 * n + 0.5)] : v[n]
            if (med <= 0) med = 1
            printf "{\"level\":%s,\"runs\":%d,\"wall_min\":%.1f,\"wall_median\":%.1f,\"wall_p90\":%.1f,\"wall_max\":%.1f,\"spread_pct\":%.1f,\"level_secs\":%d,\"script\":\"%s\",\"tip\":\"%s\",\"branch\":\"%s\",\"exe_md5\":\"%s\",\"pacing_refresh\":[%s],\"pacing_tick\":[%s],\"host_refresh_hz\":\"%s\",\"pacing_regime\":\"%s\",\"ticklock\":\"%s\",\"present_ratio\":\"%s\",\"regime_stability\":\"%s\",\"quitframe\":%d,\"script_sha\":\"%s\",\"present_max_us\":[%s],\"grid_us\":[%s],\"present_over_half\":[%s]}\n", \
lvl, n, min, med, p90, max, (max - min) * 100 / med, secs, sc, tip, br, md5, ref, tick, hf, reg, tck, rat, stable, quitf, ssha, pmax, garr, larr
        }' >> "$BASELINE"
    echo "baseline line appended: $BASELINE"
fi
echo "bench: $BENCH  (dispersion: $STATS)"
echo "results: $OUT"
