#!/usr/bin/env bash
# release_gate.sh -- run the automatable release checks per platform and print
# one PASS/FAIL/SKIPPED table. Reuses verify.sh (pixel gate) and levelbench.sh
# (scripted run + clean-quit + crash-log detection); invents no new harness.
#
#   release_gate.sh [--dry-run] [--secs N] [--out DIR] <win|deck HOST|mac HOST|all|playtest>
#
#   win          verify.sh sweep --platform win (pixel gate vs goldens/<lvl>/win)
#                + scripted-fire smoke on -level_09 (GE_INPUTSCRIPT MLB1/MLB0,
#                  the D595/D597 regression) + exit-path check (rc 0 through
#                  GE_QUITFRAME, "quit requested" log line, no ge007.crash.log)
#                + settings_cycle.sh: every F10 value row stepped + restored on a
#                  throwaway copy of the game dir (D963)
#                + the human playtest tier: prints the by-eye checklist from
#                  docs/dev/RELEASE-GATE.md (PLAYTEST markers) as a SKIPPED row and writes
#                  <out>/playtest.txt for the maintainer to fill (D1155) - a gate table is
#                  not a release decision until that record exists
#   deck HOST    queue 21 levelbench jobs through deckrunner (Steam shortcut must
#                be running on the Deck), crash-free + clean-quit + fps summary,
#                THEN a second queued batch that runs the golden recipe and
#                pixel-compares the pulled ppm frames (D1136; see "Deck pixel
#                gate" below). A SKIPPED row names the missing precondition.
#   mac HOST     over ssh: optional build, 21-level crash-free sweep + fire smoke,
#                now with the §D95 capture hygiene (staged work dir whose ini is
#                pinned the way verify.sh pins it, fresh out dir per level, the
#                per-level dump window's EXPECT_FRAMES = (end-start)/stride + 1,
#                and the completion tell is levelbench's `quit requested
#                (GE_QUITFRAME)` line — never a "frame N rendered" note).
#                No goldens exist -> crash-free + frame-count only.
#   all          every platform that is configured (HOSTs from env), else SKIPPED.
#   playtest     only the by-eye checklist + <out>/playtest.txt record (no game runs).
#
# Deck pixel gate (D1136) — why it is queued, not ssh-run:
#   an ssh-launched game run on the Deck is HIDDEN and THROTTLED by gamescope
#   (that is exactly why ~/deckrunner.sh exists: Steam launches it, and it runs
#   the benches as its own paced children). So the gate (1) stages a work dir on
#   the Deck holding the pinned gate ini + the canonical eep + the ROM +
#   pccg/pcmodels + the prebuilt bundled binary, (2) queues one levelbench job
#   per level carrying the golden recipe (per-level --dump window, --script
#   raw:20:START / raw:1:SNONE for cuba, GE_RSEED pinned, GE_FAKE_DECK=0,
#   GE_INPUTSCRIPT_MS=0 so the script steps SIM frames like verify.sh does),
#   (3) waits for ~/lb/<job>.finished for every job, (4) pulls ~/lb/<job>/ppm
#   back and runs tools_pc/framediff.py against tools_pc/golden/<level>/<set>/.
#   If the runner is not up the row is SKIPPED with that reason: the gate never
#   falls back to an ssh-launched run (a throttled run produces false REGRESSION
#   rows, §D90/§D96 class).
#
# Environment (no defaults are machine-specific):
#   GE_WIN_DIR     game dir for the Windows runs (default: <repo>/build-pc, has data/)
#   GE_DECK_HOST / GE_MAC_HOST   ssh targets for `all` (or pass as argument)
#   GE_MAC_DIR     remote game dir on the Mac (binary + data/); required for mac
#   GE_MAC_EXE     remote binary name inside GE_MAC_DIR (default: ge007)
#   GE_MAC_BUILD_CMD  optional command run in GE_MAC_DIR before the sweep
#   GE_MAC_PIXEL   set to 1 to run the mac pixel row (default OFF, D1224: the Mac
#                  sim is not run-to-run reproducible, so no mac golden set exists)
#   GE_GATE_SSH_OPTS  extra ssh/scp options
#   GE_DECK_EXE       LOCAL path (repo-relative or absolute) to the prebuilt
#                     bundled Linux artifact to stage on the Deck (built in the
#                     older-glibc WSL + tools_pc/bundle-linux.sh; §D94). Required
#                     for the deck pixel row, else SKIPPED.
#   GE_DECK_GAME      Deck game dir that supplies ge007.<romid>.z64 + pccg-*/
#                     pcmodels-* (default: <deck-home>/ge007; the live runner dir
#                     is <deck-home>/ge007-v050 — set this to match)
#   GE_DECK_GATE_DIR  Deck staging work dir (default: <deck-home>/lb/gate)
#   GE_DECK_ROMID     romid of the cart staged for the Deck runs (default ntsc-final)
#   GE_DECK_GOLDEN_SET golden set to compare against (default: deck)
#   GE_DECK_SKIP_PIXEL  set to 1 to skip the deck pixel row (e.g. crash-only run)
#   GE_DECK_PIXEL_TIER  set to 1 to ALSO run the per-pixel tier on the Deck.
#     Default OFF (D1143): the Deck's dump counter is not sim-locked against the
#     Windows run, so a per-pixel row compares two different game states, not two
#     renderers (Archives: same run, same seed, same exe content, 19-23 %).
#     The structural tier stays the gate; the pixel tier is diagnosis-only.
# Every run ends through GE_QUITFRAME (levelbench sets it); nothing is hard-killed.
# Remote temp/result files are removed after results are pulled.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DRY=0; SECS=30; OUT=; MODE=; HOST=
while [ $# -gt 0 ]; do
    case $1 in
        --dry-run|--dry) DRY=1; shift;;
        --secs) SECS=$2; shift 2;;
        --out) OUT=$2; shift 2;;
        -h|--help) awk 'NR>1 && /^#/{print; next} NR>1{exit}' "$0"; exit 0;;
        win|all|playtest) MODE=$1; shift;;
        deck|mac) MODE=$1; HOST=${2:-}
            # D1159: the host slot is positional, so a mistyped flag was swallowed as a
            # hostname — `release_gate.sh deck --dry` talked to a host named `--dry`
            # (ssh: "hostname contains invalid characters") while DRY stayed 0 and a real
            # OUT dir was created. An option in the host slot is an error, not a host.
            case "$HOST" in
              -*) echo "error: '$HOST' is not a host (dry run is --dry-run / --dry; a host is a hostname or GE_DECK_HOST/GE_MAC_HOST)" >&2; exit 2;;
            esac
            shift; [ $# -gt 0 ] && shift;;
        *) echo "unknown argument: $1" >&2; exit 2;;
    esac
done
[ -n "$MODE" ] || { sed -n 2,6p "$0" >&2; exit 2; }
[ -n "$OUT" ] || OUT="$ROOT/scratch/release-gate-$(date +%Y%m%d-%H%M%S)"
# D968: levelbench.sh cd's into --dir before creating --out, so a relative OUT
# lands under the build dir and judge_summary then reads a path that never
# existed (the fire-smoke row judged "FAIL:no summary" on a run that passed).
OUT=$(realpath "$OUT")
LEVELS="33 34 35 36 09 20 26 43 27 22 24 29 30 25 37 23 39 41 28 32 54"
FIRE='1500:START;6000:MLB1;14000:MLB0'
SSHO=${GE_GATE_SSH_OPTS:-}
ROWS=(); FAILS=0
row() { [ $DRY = 1 ] && [ "$3" = PASS ] && set -- "$1" "$2" DRY "$4"; ROWS+=("$1|$2|$3|$4"); [ "$3" = FAIL ] && FAILS=$((FAILS + 1)); }
run() { if [ $DRY = 1 ]; then echo "+ $*"; return 0; fi; "$@"; }
if [ $DRY = 1 ]; then OUT=$(mktemp -d); trap 'rm -rf "$OUT"' EXIT; else mkdir -p "$OUT"; fi

# §D95 header: every gate log is named by branch + tip sha + exe md5 + date, so a
# result can never be read without knowing what produced it.
md5_of() {
    if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | cut -d' ' -f1
    elif command -v md5 >/dev/null 2>&1; then md5 -q "$1"
    elif command -v shasum >/dev/null 2>&1; then shasum "$1" | cut -d' ' -f1
    else echo ""; fi
}
GATE_BRANCH=$(git -C "$ROOT" rev-parse --abbrev-ref HEAD 2>/dev/null || echo '?')
GATE_SHA=$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo '?')
echo "== gate run: branch=$GATE_BRANCH tip=$GATE_SHA date=$(date -u +%Y-%m-%dT%H:%M:%SZ) dry=$DRY"

# expect_frames DUMP -> (end - start) / stride + 1 (the dump window's contract,
# §D95 tell 1; the same spec tools_pc/level_sweep.sh and verify.sh use).
expect_frames() {
    local s e st; IFS='-:' read -r s e st <<< "$1"
    [[ "$st" =~ ^[0-9]+$ && "$st" -gt 0 ]] || st=1
    echo $(( (e - s) / st + 1 ))
}
# The golden recipe lives in verify.sh; read it out of there rather than copying
# it (the same trick capture_p7.sh uses, so the gate and the capture tool cannot
# drift apart).
load_golden_recipe() {
    eval "$(grep -m1 '^GOLDEN_DUMP=' "$ROOT/tools_pc/verify.sh")"
    eval "$(grep -m1 '^golden_dump_for()'  "$ROOT/tools_pc/verify.sh")"
    eval "$(grep -m1 '^golden_script_for()' "$ROOT/tools_pc/verify.sh")"
    eval "$(grep -m1 '^golden_tolpct_for()' "$ROOT/tools_pc/verify.sh")"
    eval "$(grep -m1 '^GOLDEN_SEED=' "$ROOT/tools_pc/verify.sh")"
    # D1152: the Windows goldens are only reproducible in one display regime. Read
    # the refresh it was harvested at out of verify.sh too, so the release gate
    # cannot run a sweep at 60 Hz and read the result as a pixel verdict.
    eval "$(grep -m1 '^WIN_GOLDEN_REFRESH=' "$ROOT/tools_pc/verify.sh")"
}
# name:num pairs (verify.sh's LEVELS in the same order) for the pixel gates
LEVEL_PAIRS="dam:33 facility:34 runway:35 surface1:36 bunker1:09 silo:20 frigate:26 surface2:43 bunker2:27 statue:22 archives:24 streets:29 depot:30 train:25 jungle:37 control:23 caverns:39 cradle:41 aztec:28 egypt:32 cuba:54"

# judge_summary FILE -> "PASS" or "FAIL:<why>" from a levelbench summary.txt
judge_summary() {
    local f=$1
    [ -s "$f" ] || { echo "FAIL:no summary"; return; }
    # D1155: levelbench writes `exit=<rc> wall_s=<n>` (the wall-seconds field landed
    # with D1154). The old anchor `^exit=0$` stopped matching and read a clean 30 s
    # run as a failure -- the D1148 trap-5 shape, a metric-line format change seen as
    # a level defect. Match the field, not the whole line.
    grep -qE '^exit=0([[:space:]]|$)' "$f" || { echo "FAIL:rc $(grep -m1 '^exit=' "$f" | sed -E 's/^exit=([0-9]+).*/\1/')"; return; }
    grep -q 'CRASH LOG PRESENT' "$f" && { echo "FAIL:crash log"; return; }
    grep -q 'no clean quit line' "$f" && { echo "FAIL:no clean quit"; return; }
    echo PASS
}

gate_win() {
    local d=${GE_WIN_DIR:-$ROOT/build-pc} v rc regime
    load_golden_recipe
    regime=${WIN_GOLDEN_REFRESH:-}
    echo "== win: pixel sweep"
    if [ -z "$regime" ]; then
        # Fail closed rather than run an unguarded sweep: without the regime guard a
        # 60 Hz panel prints PASS rows that are not verdicts (D1152).
        row win "verify.sh sweep (21 lvls vs win goldens)" FAIL "verify.sh declares no WIN_GOLDEN_REFRESH: the D1152 pacing-regime guard cannot be applied"
    elif [ $DRY = 1 ]; then
        echo "+ $ROOT/tools_pc/verify.sh sweep --platform win -j 1 --require-refresh $regime"; rc=0
        row win "verify.sh sweep (21 lvls vs win goldens)" PASS "-j 1 --require-refresh $regime (D1152)"
    else
        "$ROOT/tools_pc/verify.sh" sweep --platform win -j 1 --require-refresh "$regime" | tee "$OUT/win-sweep.txt"; rc=${PIPESTATUS[0]}
        if [ $rc = 0 ]; then row win "verify.sh sweep (21 lvls vs win goldens)" PASS "-j 1 --require-refresh $regime (D1152)"
        else row win "verify.sh sweep (21 lvls vs win goldens)" FAIL "rc $rc (a level regressed, or the regime guard tripped and closed the gate); see win-sweep.txt"; fi
    fi
    echo "== win: scripted-fire smoke + exit path (level 09)"
    run "$ROOT/tools_pc/levelbench.sh" --dir "$d" --secs "$SECS" --script "raw:$FIRE" \
        --out "$OUT/win-fire" 09
    if [ $DRY = 1 ]; then v=PASS; else v=$(judge_summary "$OUT/win-fire/summary.txt"); fi
    if [ "$v" = PASS ]; then
        row win "fire smoke -level_09 (MLB1/MLB0)" PASS ""
        row win "exit path (rc 0 via GE_QUITFRAME, no crash log)" PASS ""
    else
        row win "fire smoke / exit path -level_09" FAIL "${v#FAIL:}"
    fi
    echo "== win: settings cycle (every F10 value row, level 09)"
    if [ $DRY = 1 ]; then
        echo "+ $ROOT/tools_pc/settings_cycle.sh --dir $d 09"; rc=0
    else
        "$ROOT/tools_pc/settings_cycle.sh" --dir "$d" 09 > "$OUT/win-settings.txt" 2>&1; rc=$?
    fi
    if [ $rc = 0 ]; then row win "settings cycle (apply/restore/no rebuild/no slow frame)" PASS ""
    else row win "settings cycle (apply/restore/no rebuild/no slow frame)" FAIL "rc $rc, see win-settings.txt"; fi
    gate_playtest
}

# Human playtest tier (D1155). The automatable table certifies build identity, crash-freedom,
# clean exit, settings round-trip and pixel reproducibility - nothing about feel, and several
# known issues in this line (Bunker 1/2 softness at 90 fps, Windows alt-tab haze, level-start
# audio silence) are by-eye by nature. The item list lives in docs/dev/RELEASE-GATE.md between
# the PLAYTEST markers and is READ OUT OF THERE rather than copied, the same idiom as
# load_golden_recipe(): the driver and the doc cannot drift apart. The row is SKIPPED on purpose:
# automation must not be able to print PASS for a check no machine performed.
PLAYTEST_DUE=0
gate_playtest() {
    local d=${GE_WIN_DIR:-$ROOT/build-pc} doc="$ROOT/docs/dev/RELEASE-GATE.md" n
    PLAYTEST_DUE=1
    if [ ! -f "$doc" ]; then
        row win "human playtest pass (by eye)" FAIL "$doc missing: the checklist has no source"
        return
    fi
    n=$(awk '/^<!-- PLAYTEST-BEGIN -->/{f=1;next} /^<!-- PLAYTEST-END -->/{f=0} f && /^- \[ \]/{c++} END{print c+0}' "$doc")
    if [ "$n" = 0 ]; then
        row win "human playtest pass (by eye)" FAIL "no '- [ ]' items between the PLAYTEST markers in $doc"
        return
    fi
    if [ $DRY = 0 ]; then
        {
            echo "Human playtest record - docs/dev/RELEASE-GATE.md explains the why of each item."
            echo "game dir        : $d"
            echo "exe md5         : ______  (from ./ge007*.exe, md5sum)"
            echo "build stamp     : ______  (./ge007*.exe --version; 'unknown' means rebuild first, D1150)"
            echo "panel refresh Hz: ______  (the win goldens are 120 Hz, D1152)"
            echo "save+ini copied aside before playing? [ ]   restored before the next gate run? [ ]  (D1123, D1129, D1152)"
            echo "maintainer / date: ____________"
            echo
            awk '/^<!-- PLAYTEST-BEGIN -->/{f=1;next} /^<!-- PLAYTEST-END -->/{f=0} f' "$doc"
            echo
            echo "Report shape per item: PASS | KNOWN (<Dxx>) | NEW (level, exe md5, panel refresh, ini keys set)."
        } > "$OUT/playtest.txt"
    fi
    row win "human playtest pass (by eye, $n items)" SKIPPED "not automatable; checklist written to playtest.txt"
}

name_for_num() {   # verify.sh's level numbers -> golden directory names
    local p; for p in $LEVEL_PAIRS; do [ "${p##*:}" = "$1" ] && { echo "${p%%:*}"; return; }; done
    echo "level_$1"
}

gate_mac() {
    local h=${HOST:-${GE_MAC_HOST:-}} dir=${GE_MAC_DIR:-} exe=${GE_MAC_EXE:-ge007} l name v bad=0 badl=
    local macwd=gatewd gw romid=${GE_MAC_ROMID:-ntsc-final} fps absdir dump exp got
    if [ -z "$h" ] || [ -z "$dir" ]; then
        row mac "all checks" SKIPPED "no host (arg/GE_MAC_HOST) or GE_MAC_DIR"; return
    fi
    load_golden_recipe
    case "$romid" in pal-final) fps=50 ;; *) fps=60 ;; esac
    if [ $DRY = 1 ]; then absdir=$dir; echo "+ ssh $h cd '$dir' && pwd (absdir)"
    else
        absdir=$(ssh $SSHO "$h" "cd '$dir' && pwd" 2>/dev/null); [ -n "$absdir" ] || absdir=$dir
        echo "mac artifact: $absdir/$exe md5=$(ssh $SSHO "$h" "md5 -q '$absdir/$exe' 2>/dev/null || md5sum '$absdir/$exe' | cut -d' ' -f1") romid=$romid"
    fi
    # shellcheck disable=SC2086  # SSHO is an option list
    run scp $SSHO "$ROOT/tools_pc/levelbench.sh" "$h:$dir/levelbench.sh"
    # shellcheck disable=SC2086
    [ -n "${GE_MAC_BUILD_CMD:-}" ] && run ssh $SSHO "$h" "cd '$dir' && $GE_MAC_BUILD_CMD"
    # Stage a throwaway work dir pinned the way verify.sh's stage_workdir pins it
    # (D529/D966/D1129): the cart + sidecars, the CANONICAL eep, a defaults-only
    # 640x480 ini whose FpsCap equals the region's sim rate. A personal ini or a
    # local playtest save is never the gate's input (§D95 hygiene).
    run ssh $SSHO "$h" "cd '$dir' && rm -rf $macwd && mkdir -p $macwd/data && cp -r data/ge007.$romid.z64 data/pccg-$romid data/pcmodels-$romid $macwd/data/"
    run scp $SSHO "$ROOT/tools_pc/golden/ge007.eep" "$h:$dir/$macwd/data/ge007.eep"
    run ssh $SSHO "$h" "printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\nFpsCap = $fps\n' > '$dir/$macwd/data/ge007.ini'"
    for l in $LEVELS; do
        name=$(name_for_num "$l"); dump=$(golden_dump_for "$name")
        # `rm -rf gate-$l` BEFORE the run: a reused capture dir is an accumulator
        # that reports last week's frame count (§D95 tell 2), and a stale crash log
        # in it reads as a crash that never happened.
        # shellcheck disable=SC2086
        # --out must be ABSOLUTE here: levelbench.sh cds into --dir ($macwd) before it
        # mkdir -p "$OUT", so a relative --out lands in $dir/$macwd/gate-$l while this
        # harness reads $dir/gate-$l -> every row judged "no summary" although every run
        # is healthy (D1148; the D968 family - a relative path consumed by a tool that
        # changes directory first). Frame count uses find, not an ls glob: the remote
        # default shell is zsh, which errors on a non-matching glob instead of yielding
        # an empty list. A missing summary now names itself as a harness bug.
        gw="$absdir/gate-$l"
        # The same pinned ini as the staging line above, re-written per level:
        # configSave rewrites the whole file on every clean exit, so a once-pinned
        # ini is really only pinned for level 1 (D529/D966 family, §D95).
        # shellcheck disable=SC2086
        run ssh $SSHO "$h" "cd '$dir' && rm -rf '$gw' && printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\nFpsCap = $fps\n' > '$macwd/data/ge007.ini' && bash levelbench.sh --dir $macwd --exe '$absdir/$exe' --secs $SECS --script 'raw:$FIRE' --dump '$dump' --out '$gw' $l >/dev/null 2>&1; if [ -f '$gw/summary.txt' ]; then cat '$gw/summary.txt'; else echo 'HARNESS ERROR: no summary.txt at $gw (staging path bug, not a game failure)'; fi; echo \"frames=\$(find '$gw/ppm' -name '*.ppm' 2>/dev/null | wc -l)\"; rm -rf '$gw'" \
            > "$OUT/mac-$l.txt" 2>&1
        [ $DRY = 1 ] && continue
        v=$(judge_summary "$OUT/mac-$l.txt")
        # Completion tell: judge_summary tests levelbench's `quit requested
        # (GE_QUITFRAME)` line (via its 'no clean quit line' marker), NOT a
        # 'frame N rendered' note (those print on the stride, §D95 tell 3). The
        # frame count is checked against the dump window's expectation.
        # macOS `wc -l` right-pads its count to 8 columns ("       3") while
        # expect_frames emits "3", so the string compare mismatched every level even
        # though every level captured exactly the expected 3 frames (D1148). Normalize
        # the number, and compare numerically when both sides are numbers.
        exp=$(expect_frames "$dump"); got=$(sed -n 's/^frames=//p' "$OUT/mac-$l.txt" | tail -1 | tr -d '[:space:]')
        if [ "$v" = PASS ]; then
            case "$got$exp" in
                *[!0-9]*) [ "$got" != "$exp" ] && v="FAIL:frames=$got expected=$exp (window $dump, §D95)";;
                *) [ "$got" -ne "$exp" ] && v="FAIL:frames=$got expected=$exp (window $dump, §D95)";;
            esac
        fi
        [ "$v" = PASS ] || { bad=$((bad + 1)); badl="$badl $l(${v#FAIL:})"; }
    done
    # shellcheck disable=SC2086
    # zsh aborts the WHOLE command on a non-matching glob ("no matches found"), so a
    # `rm -rf gate-*` cleanup silently does nothing when no gate-* dir exists - leaving
    # the previous sweep's capture dirs behind to be mistaken for this run's (D1148).
    # find-based removal has no glob to fail on.
    run ssh $SSHO "$h" "cd '$dir' && rm -rf levelbench.sh $macwd ppm ge007.crash.log; find . -maxdepth 1 -name 'gate-*' -exec rm -rf {} +"
    if [ $bad = 0 ]; then row mac "21-level crash-free + fire smoke + expected frame count" PASS "fresh dirs, verify.sh-pinned ini, quit-line tell (§D95)"
    else row mac "21-level crash-free + fire smoke + expected frame count" FAIL "$bad bad:$badl"; fi
}

# --- macOS pixel tier (v0.7.0 Mac parity) --------------------------------
# The golden recipe on the Mac, spelled like the Deck tier (per-level fresh dir,
# pinned ini + canonical eep, golden --dump window and --script, pinned seed,
# GE_INPUTSCRIPT_MS=0) but launched over ssh, which macOS allows (D1148: the
# ssh-launched sweep paces and captures normally). Frames come back and are
# compared with framediff against tools_pc/golden/<lvl>/<set> (default set
# `mac`). GE_MAC_PIXEL_CAPTURE=1 writes that set from the run instead (a
# maintainer-approved capture; re-run without it to prove the set reproduces).
# Opt-in: the row runs only with GE_MAC_PIXEL=1 (or a capture). D1224: on the
# 60 Hz MacBook Air two runs of the same exe end in different sim states, so a
# captured set failed 20/21 against itself; no mac set is committed.
gate_mac_pixel() {
    local h=${HOST:-${GE_MAC_HOST:-}} dir=${GE_MAC_DIR:-} exe=${GE_MAC_EXE:-ge007}
    local gset=${GE_MAC_GOLDEN_SET:-mac} cap=${GE_MAC_PIXEL_CAPTURE:-0}
    local romid=${GE_MAC_ROMID:-ntsc-final} fps absdir p name l dump script lo hi step last qf secs wd
    local exp got v fd frc tolpct bad=0 badl= have=0 n=0 py=""
    local chk="pixel compare vs $gset goldens (golden recipe over ssh + framediff)"
    [ "$cap" = 1 ] && chk="CAPTURE $gset golden set (golden recipe over ssh)"
    # D1224: two runs of one Mac exe diverge in sim state (60 Hz panel, no
    # display-locked tick), so no golden set reproduces; the row is opt-in.
    if [ "${GE_MAC_PIXEL:-0}" != 1 ] && [ "$cap" != 1 ]; then
        row mac "$chk" SKIPPED "opt-in GE_MAC_PIXEL=1 (Mac sim not run-to-run reproducible, D1224)"; return; fi
    if [ -z "$h" ] || [ -z "$dir" ]; then row mac "$chk" SKIPPED "no host (arg/GE_MAC_HOST) or GE_MAC_DIR"; return; fi
    if [ "$cap" != 1 ]; then
        for p in $LEVEL_PAIRS; do name=${p%%:*}
            ls "$ROOT/tools_pc/golden/$name/$gset"/*.png >/dev/null 2>&1 && have=$((have + 1))
        done
        [ $have = 0 ] && { row mac "$chk" SKIPPED "no '$gset' goldens under tools_pc/golden/<lvl>/$gset"; return; }
    else
        for py in python3 python; do "$py" -c 'import PIL' >/dev/null 2>&1 && break; py=""; done
        [ -n "$py" ] || { row mac "$chk" FAIL "no python with Pillow to write the PNGs"; return 0; }
    fi
    load_golden_recipe
    case "$romid" in pal-final) fps=50 ;; *) fps=60 ;; esac
    if [ $DRY = 1 ]; then absdir=$dir
    else absdir=$(ssh $SSHO "$h" "cd '$dir' && pwd" 2>/dev/null); [ -n "$absdir" ] || absdir=$dir; fi
    wd="$absdir/gpx"
    echo "mac pixel artifact: $absdir/$exe set=$gset capture=$cap romid=$romid"
    # shellcheck disable=SC2086
    run scp $SSHO "$ROOT/tools_pc/levelbench.sh" "$h:$dir/levelbench.sh"
    # shellcheck disable=SC2086
    run ssh $SSHO "$h" "rm -rf '$wd' && mkdir -p '$wd/_seed/data' && cd '$dir' && cp -r data/ge007.$romid.z64 data/pccg-$romid data/pcmodels-$romid '$wd/_seed/data/' && printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\nFpsCap = $fps\n' > '$wd/_seed/data/ge007.ini'"
    # shellcheck disable=SC2086
    run scp $SSHO "$ROOT/tools_pc/golden/ge007.eep" "$h:$wd/_seed/data/ge007.eep"
    for p in $LEVEL_PAIRS; do
        name=${p%%:*}; l=${p##*:}; n=$((n + 1))
        dump=$(golden_dump_for "$name"); script=$(golden_script_for "$name")
        IFS='-:' read -r lo hi step <<< "$dump"
        last=$(( lo + step * ((hi - lo) / step) )); qf=$(( last + 2 )); secs=$(( (qf + 59) / 60 + 60 ))
        # One fresh dir per level (D1137: a clean exit rewrites the ini; a shared ppm/
        # mixes runs). levelbench's level goes BEFORE the env args (D1142) and --out is
        # absolute (D1148).
        # shellcheck disable=SC2086
        run ssh $SSHO "$h" "cd '$dir' && rm -rf '$wd/$name' && mkdir -p '$wd/$name' && cp -r '$wd/_seed/data' '$wd/$name/data' && bash levelbench.sh --dir '$wd/$name' --exe '$absdir/$exe' --secs $secs --script 'raw:$script' --dump '$dump' --out '$wd/$name/out' $l GE_RSEED=$GOLDEN_SEED GE_FAKE_DECK=0 GE_INPUTSCRIPT_MS=0 >/dev/null 2>&1; cat '$wd/$name/out/summary.txt' 2>/dev/null || echo 'HARNESS ERROR: no summary.txt at $wd/$name/out'" > "$OUT/macpx-$name.txt" 2>&1
        [ $DRY = 1 ] && continue
        rm -rf "$OUT/mac-pixel/$name"; mkdir -p "$OUT/mac-pixel/$name"
        # shellcheck disable=SC2086
        scp $SSHO -r "$h:$wd/$name/out/ppm" "$OUT/mac-pixel/$name/" >/dev/null 2>&1
        v=$(judge_summary "$OUT/macpx-$name.txt")
        exp=$(expect_frames "$dump")
        got=$(ls "$OUT/mac-pixel/$name/ppm"/*.ppm 2>/dev/null | wc -l | tr -d '[:space:]')
        [ "$v" = PASS ] && [ "$got" != "$exp" ] && v="FAIL:frames=$got expected=$exp (window $dump, §D95)"
        if [ "$v" = PASS ] && [ "$cap" = 1 ]; then
            local g="$ROOT/tools_pc/golden/$name/$gset" f
            rm -rf "$g"; mkdir -p "$g"
            for f in "$OUT/mac-pixel/$name/ppm"/*.ppm; do
                "$py" -c "import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])" "$f" "$g/$(basename "$f" .ppm).png" || v="FAIL:png write"
            done
        elif [ "$v" = PASS ]; then
            if ! ls "$ROOT/tools_pc/golden/$name/$gset"/*.png >/dev/null 2>&1; then v="FAIL:no $gset golden for $name"
            else
                fd=$(python3 "$ROOT/tools_pc/framediff.py" "$OUT/mac-pixel/$name/ppm" --golden "$ROOT/tools_pc/golden/$name/$gset" 2>&1); frc=$?
                echo "$fd" > "$OUT/macpx-$name-framediff.txt"
                if [ $frc = 3 ]; then v="FAIL:capture size != golden size"
                elif [ $frc = 1 ]; then v="FAIL:framediff structural vs $gset"
                elif [ $frc = 2 ]; then v="FAIL:framediff found no matching stems (window $dump)"
                else
                    # Same per-level tolerance table as verify.sh (empty = structural only, e.g. cuba).
                    tolpct=$(golden_tolpct_for "$name")
                    if [ -n "$tolpct" ]; then
                        python3 "$ROOT/tools_pc/framediff.py" "$OUT/mac-pixel/$name/ppm" --golden "$ROOT/tools_pc/golden/$name/$gset" --exact --tol 2 --tol-pct "$tolpct" > "$OUT/macpx-$name-exact.txt" 2>&1 ||
                            v="FAIL:per-pixel over tol 2 (limit ${tolpct}%)"
                    fi
                fi
            fi
        fi
        echo "mac pixel $name: $v (frames $got/$exp)"
        [ "$v" = PASS ] || { bad=$((bad + 1)); badl="$badl $name(${v#FAIL:})"; }
    done
    [ $DRY = 1 ] && { row mac "$chk" PASS "dry-run: nothing launched"; return; }
    # shellcheck disable=SC2086
    run ssh $SSHO "$h" "rm -rf '$wd' '$dir/levelbench.sh'"
    if [ $bad = 0 ]; then row mac "$chk" PASS "$n/21 levels"
    else row mac "$chk" FAIL "$bad bad:$badl"; fi
}

# --- Deck pixel gate (D1136) ----------------------------------------------
# Queued through deckrunner, NEVER ssh-launched: a game run started over ssh on
# the Deck is hidden + throttled by gamescope, which is the whole reason
# ~/deckrunner.sh exists (Steam launches it, so its children are shown and
# paced). A throttled run moves the sim state at a given stem and manufactures
# REGRESSION rows (§D90), so a missing runner SKIPS this row.
gate_deck_pixel() {
    local h=$1 exe=${GE_DECK_EXE:-} gset=${GE_DECK_GOLDEN_SET:-deck}
    local l name p job dump script lo hi step last qf secs exp got v tolpct fd frc
    local n=0 bad=0 badl= have=0 missing="" stalled=0 jobs_done=0 t=0 total=0 romid fps home wd game exe_local pre
    local chk="structural tier vs $gset goldens (deckrunner queue + framediff; pixel tier opt-in GE_DECK_PIXEL_TIER=1, §D1143)"
    [ "${GE_DECK_PIXEL_TIER:-0}" = 1 ] && chk="pixel compare vs $gset goldens (deckrunner queue + framediff)"
    if [ "${GE_DECK_SKIP_PIXEL:-0}" = 1 ]; then row deck "$chk" SKIPPED "GE_DECK_SKIP_PIXEL=1"; return; fi
    if [ -z "$h" ]; then row deck "$chk" SKIPPED "no host (arg/GE_DECK_HOST)"; return; fi
    if [ -z "$exe" ]; then
        row deck "$chk" SKIPPED "GE_DECK_EXE unset: no prebuilt Linux artifact to stage (build in the older-glibc WSL + bundle-linux.sh; §D94)"; return
    fi
    if [ -f "$exe" ]; then exe_local=$exe
    elif [ -f "$ROOT/$exe" ]; then exe_local="$ROOT/$exe"
    else row deck "$chk" SKIPPED "GE_DECK_EXE '$exe' not found locally (repo-relative or absolute)"; return; fi
    case "$exe_local" in
        *.exe) row deck "$chk" SKIPPED "GE_DECK_EXE '$exe_local' is a Windows .exe; the Deck gate needs the Linux bundle"; return ;;
    esac
    for p in $LEVEL_PAIRS; do name=${p%%:*}
        if ls "$ROOT/tools_pc/golden/$name/$gset"/*.png >/dev/null 2>&1; then have=$((have + 1)); else missing="$missing $name"; fi
    done
    if [ $have = 0 ]; then
        row deck "$chk" SKIPPED "no '$gset' goldens under tools_pc/golden/<lvl>/$gset (creating a set is a maintainer decision)"; return
    fi
    load_golden_recipe
    if [ $DRY = 1 ]; then echo "+ ssh $h pgrep -c -f 'bash [^ ]*deckrunner\.sh' (pre-flight: no runner shell -> this row is SKIPPED)"
    else
        ssh $SSHO "$h" 'pgrep -af deckrunner.sh' >/dev/null 2>&1 || {
            row deck "$chk" SKIPPED "deckrunner.sh is not running on the Deck (start the Steam shortcut); the gate never ssh-launches a game run (hidden + throttled)"; return; }
        # Duplicate runners are a FAIL, not a note (D1142): two instances claim the
        # same job and the loser's `rm -rf ~/lb/<name>` deletes the winner's frames.
        # Count ONLY runner shells (D1144 tell T2): `pgrep -af deckrunner.sh` also
        # matches Steam's `reaper … -- /home/deck/deckrunner.sh` parent and the ssh
        # probe line itself, so a healthy single-runner Deck read 3 and this row
        # failed spuriously. The flock (D1142) makes a real duplicate impossible,
        # so a count > 1 here means the detector is wrong - but it stays a FAIL,
        # because two shells claiming jobs is exactly the failure the flock guards.
        # 2026-11-26: an idle runner's polling loop briefly forks subshells that
        # carry the same cmdline, so a plain count read 2 at random. Count only
        # runner shells whose parent is not itself a runner shell.
        runs=$(ssh $SSHO "$h" 'R=$(pgrep -f "bash [^ ]*deckrunner\.sh"); n=0; for p in $R; do pp=$(ps -o ppid= -p $p 2>/dev/null | tr -d " "); [ -n "$pp" ] || continue; printf "%s\n" $R | grep -qx "$pp" || n=$((n+1)); done; echo $n' 2>/dev/null || echo 0)
        if [ "${runs:-0}" -lt 1 ]; then
            row deck "$chk" SKIPPED "no deckrunner.sh shell is running on the Deck (start the Steam shortcut); the gate never ssh-launches a game run (hidden + throttled)"; return
        fi
        if [ "$runs" -gt 1 ]; then
            row deck "$chk" FAIL "$runs deckrunner.sh shells live on the Deck (they steal each other's jobs); stop the extras"; return 0
        fi
    fi
    romid=${GE_DECK_ROMID:-ntsc-final}
    case "$romid" in pal-final) fps=50 ;; *) fps=60 ;; esac
    if [ $DRY = 1 ]; then home='<deck-home>'
    else home=$(ssh $SSHO "$h" 'echo "$HOME"' 2>/dev/null); [ -n "$home" ] || home=""; fi
    wd=${GE_DECK_GATE_DIR:-$home/lb/gate}
    game=${GE_DECK_GAME:-$home/ge007}
    echo "deck artifact: $exe_local md5=$(md5_of "$exe_local") romid=$romid golden_set=$gset staged=$wd (cart from $game)"
    run scp $SSHO "$ROOT/tools_pc/levelbench.sh" "$h:levelbench.sh"
    # One work dir PER LEVEL (D1137). A single shared dir contaminates the sweep:
    # a clean exit rewrites data/ge007.ini with the game's own defaults, so job 2+
    # would run with the rewritten ini instead of the pin below; and a run the
    # watchdog kills can still be writing ppm frames into the shared ppm/ when the
    # next job starts, so the next job moves a dead run's frames into its own set
    # (measured 2026-10-23 with a shared dir: 8/21 jobs captured zero frames, one
    # captured 5 instead of 3). verify.sh gets this by making a fresh temp dir per
    # level; the runner has no such step, so the gate stages 21 dirs up front.
    # CLEAN FIRST, then stage (D1144: the previous order created `$wd/_seed/data`
    # and immediately deleted it with `rm -rf $wd/*/` — `_seed/` matches `$wd/*/`.
    # Every downstream step then failed: the cart cp, the pinned ini, and all 21
    # per-level copies, so the queue filled with 21 jobs whose dirs did not exist
    # and the row reported "0/21 jobs finished ... (deckrunner stalled?)".)
    run ssh $SSHO "$h" "rm -rf '$wd'/* && mkdir -p '$wd/_seed/data'"
    run scp $SSHO "$exe_local" "$h:$wd/ge007"
    for so in "$(dirname "$exe_local")"/*.so*; do [ -e "$so" ] && run scp $SSHO "$so" "$h:$wd/"; done
    run ssh $SSHO "$h" "chmod +x '$wd/ge007'"
    # The eep goes in the SEED, not in a loose `$wd/data` that the per-level copy
    # never reads (D1144: it scp'd to `$wd/data/`, a dir the cleanup had just
    # removed, so the upload failed and no job ever had a save).
    run scp $SSHO "$ROOT/tools_pc/golden/ge007.eep" "$h:$wd/_seed/data/ge007.eep"
    run ssh $SSHO "$h" "cp -r '$game/data/ge007.$romid.z64' '$game/data/pccg-$romid' '$game/data/pcmodels-$romid' '$wd/_seed/data/'"
    # The pinned gate ini, identical to verify.sh's stage_workdir: 640x480
    # defaults-only + DeckPresetApplied = 1 (without it the D283 preset switches
    # the Deck to 1280x800 fullscreen and nothing compares) + FpsCap = sim rate.
    # FpsCap = sim rate. Written into the seed only, then copied per level: the
    # seed dir is never run, so every job sees the pin, not a rewritten ini.
    run ssh $SSHO "$h" "printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\nFpsCap = $fps\n' > '$wd/_seed/data/ge007.ini'"
    local -a JOB JNAME JEXP JDUMP
    pre="gpx$(date +%H%M%S)"
    for p in $LEVEL_PAIRS; do
        name=${p%%:*}; l=${p##*:}; n=$((n + 1))
        job=$(printf '%s-%03d-%s' "$pre" "$n" "$l")
        dump=$(golden_dump_for "$name"); script=$(golden_script_for "$name")
        IFS='-:' read -r lo hi step <<< "$dump"
        last=$(( lo + step * ((hi - lo) / step) )); qf=$(( last + 2 )); secs=$(( (qf + 59) / 60 ))
        total=$(( total + secs + 90 ))
        JOB[$n]=$job; JNAME[$n]=$name; JEXP[$n]=$(expect_frames "$dump"); JDUMP[$n]=$dump
        # The job line is the golden recipe, spelled for levelbench: per-level
        # --dump window, --script raw:<golden script>, pinned seed, GE_FAKE_DECK=0
        # (the shipped Deck path, not a faked one), GE_INPUTSCRIPT_MS=0 so the
        # script slots step SIM frames exactly like verify.sh's direct run does.
        # ORDERING LAW (D1142): levelbench.sh is `[options] <level> [ENV=VAL ...]`,
        # so the level goes immediately after the options and BEFORE the env args.
        # With the level last, levelbench takes `GE_RSEED=0x...` as the level, the
        # real level number reaches `env` as a command, and the job dies at 127
        # with zero frames while the queue still writes a .finished marker.
        # --out MUST be spelled and absolute (D1148). With no --out, levelbench falls
        # back to OUT="levelbench/L<LVL>-<timestamp>", a RELATIVE path it resolves
        # after its own `cd "$DIR"` - so the captures land in
        # $wd/<name>/levelbench/L33-<stamp>/ppm while this tier harvested
        # ~/lb/<job>/ppm, a directory that only ever holds the runner's summary.txt.
        # The Deck pixel tier therefore compared an empty set on every run it ever did.
        run ssh $SSHO "$h" "mkdir -p ~/lb/queue '$wd/$name' && cp -r '$wd/_seed/data' '$wd/$name/data' && rm -f '$wd/$name'/ppm/frame_*.ppm && echo '--dir $wd/$name --exe $wd/ge007 --secs $secs --script raw:$script --dump $dump --out $wd/$name $l GE_RSEED=$GOLDEN_SEED GE_FAKE_DECK=0 GE_INPUTSCRIPT_MS=0' > ~/lb/queue/$job.job"
    done
    max=$(( total + 600 ))
    if [ $DRY = 1 ]; then
        echo "+ poll: ssh $h ls ~/lb/$pre-*.finished until $n (timeout ${max}s)"
        for p in $LEVEL_PAIRS; do name=${p%%:*}
            echo "+ scp -r $h:$wd/<name>/ppm -> $OUT/deck-pixel/$name/ppm; framediff.py vs tools_pc/golden/$name/$gset"; done
        row deck "$chk" PASS "$have/21 levels have $gset goldens (dry-run: nothing launched)"
        return
    fi
    while :; do
        jobs_done=$(ssh $SSHO "$h" "ls ~/lb/$pre-*.finished 2>/dev/null | wc -l" 2>/dev/null)
        [ "${jobs_done:-0}" -ge "$n" ] && break
        sleep 20; t=$((t + 20))
        [ $t -ge $max ] && { stalled=1; echo "deck pixel gate: $jobs_done/$n jobs finished after ${max}s (deckrunner stalled?)" >&2; break; }
    done
    deck_swept=1   # summaries below are from a staged sweep with the release artifact (D1148)
    for i in $(seq 1 $n); do
        name=${JNAME[$i]}; job=${JOB[$i]}; exp=${JEXP[$i]}; dump=${JDUMP[$i]}
        # The summary lives where --out says it lives (D1149): levelbench writes
        # run.txt / stdout.txt / ge007.log / summary.txt / ppm/ all under $OUT. This
        # tier spells --out $wd/$name in the job line, which OVERRIDES the runner's
        # own default `--out ~/lb/<job>` (levelbench takes the last --out), so reading
        # ~/lb/<job>/summary.txt here was reading a directory this tier had emptied.
        # Fall back to the runner's location so a job queued without --out still judges.
        run ssh $SSHO "$h" "cat '$wd/$name/summary.txt' 2>/dev/null || cat ~/lb/$job/summary.txt" > "$OUT/deck-$name.txt" 2>&1
        [ -s "$OUT/deck-$name.txt" ] || echo "HARNESS ERROR: no summary at $wd/$name/summary.txt or ~/lb/$job/summary.txt (staging path, not a game failure)" >> "$OUT/deck-$name.txt"
        mkdir -p "$OUT/deck-pixel/$name"
        scp $SSHO -r "$h:$wd/$name/ppm" "$OUT/deck-pixel/$name/" >/dev/null 2>&1
        v=$(judge_summary "$OUT/deck-$name.txt")
        got=$(ls "$OUT/deck-pixel/$name/ppm"/*.ppm 2>/dev/null | wc -l | tr -d '[:space:]')
        [ "$v" = PASS ] && [ "$got" != "$exp" ] && v="FAIL:frames=$got expected=$exp (window $dump, §D95)"
        if [ "$v" = PASS ]; then
            fd=$(python3 "$ROOT/tools_pc/framediff.py" "$OUT/deck-pixel/$name/ppm" --golden "$ROOT/tools_pc/golden/$name/$gset" 2>&1); frc=$?
            if [ $frc = 3 ]; then v="FAIL:capture size != golden size (never compared)"
            elif [ $frc = 1 ]; then v="FAIL:framediff structural vs $gset"
            elif [ $frc = 2 ]; then v="FAIL:framediff found no matching stems (window $dump)"
            else
                # D1143: pixel verdicts are opt-in on the Deck (see header). The
                # structural tier above is the gate; a pixel row here would be a
                # state-comparison artifact, not a platform verdict.
                tolpct=
                [ "${GE_DECK_PIXEL_TIER:-0}" = 1 ] && tolpct=$(golden_tolpct_for "$name")
                if [ -n "$tolpct" ]; then
                    python3 "$ROOT/tools_pc/framediff.py" "$OUT/deck-pixel/$name/ppm" --golden "$ROOT/tools_pc/golden/$name/$gset" --exact --tol 2 --tol-pct "$tolpct" > "$OUT/deck-$name-exact.txt" 2>&1 ||
                        v="FAIL:per-pixel over tol 2 (limit ${tolpct}%)"
                fi
            fi
        fi
        [ "$v" = PASS ] || { bad=$((bad + 1)); badl="$badl $name(${v#FAIL:})"; }
    done
    run ssh $SSHO "$h" "rm -rf ~/lb/$pre-* ~/lb/done/$pre-* '$wd'"
    local note="$have/21 levels carry $gset goldens; exe md5 $(md5_of "$exe_local")"
    [ -n "$missing" ] && note="$note; ungated (no golden):$missing"
    if [ $stalled = 1 ]; then row deck "$chk" FAIL "$jobs_done/$n jobs finished in ${max}s (deckrunner stalled?)"
    elif [ $bad = 0 ]; then row deck "$chk" PASS "$note; frame counts = window expectation (§D95)"
    else row deck "$chk" FAIL "$bad bad:$badl ($note)"; fi
}


gate_deck() {
    local h=${HOST:-${GE_DECK_HOST:-}} l n=0 v bad=0 badl= name t pre last max
    if [ -z "$h" ]; then row deck "all checks" SKIPPED "no host (arg/GE_DECK_HOST)"; gate_deck_pixel ""; return; fi
    echo "== deck: checking for duplicate deckrunner instances"
    if [ $DRY = 1 ]; then echo "+ ssh $h pgrep -af deckrunner.sh"; else
        # shellcheck disable=SC2086
        ssh $SSHO "$h" 'pgrep -af deckrunner.sh' || true
        echo "(if more than one deckrunner.sh is listed, stop the extras before continuing)"
    fi
    # shellcheck disable=SC2086
    run scp $SSHO "$ROOT/tools_pc/levelbench.sh" "$h:levelbench.sh"
    # ONE staged Deck sweep, two rows (D1148). The crash tier used to queue its own
    # 21 jobs written as `--secs N --script fight <level>` with NO --dir/--exe, so
    # deckrunner ran them in its default game dir ($GE_GAMEDIR, i.e. ~/ge007) with
    # the Deck's installed binary: levelbench's `cd "$DIR" || exit 2` died at once,
    # no summary was ever written, and the row printed 21 `FAIL(rc )` inside 20 s
    # while the release artifact under test was never executed. Staging the artifact
    # is gate_deck_pixel's job, and everything the crash tier wants (exit code,
    # clean-quit tell, crash-log presence) is already in the golden-recipe summaries
    # that tier pulls. Gating the same sweep twice, badly, was the bug.
    gate_deck_pixel "$h"
    if [ "${deck_swept:-0}" != 1 ]; then
        row deck "21-level crash-free + clean quit (staged release artifact)" SKIPPED "no staged Deck sweep ran - see the structural-tier row for the reason"
    else
        bad=0; badl=
        for p in $LEVEL_PAIRS; do
            name=${p%%:*}
            v=$(judge_summary "$OUT/deck-$name.txt")
            [ "$v" = PASS ] || { bad=$((bad + 1)); badl="$badl $name(${v#FAIL:})"; }
        done
        if [ $bad = 0 ]; then
            row deck "21-level crash-free + clean quit (staged release artifact)" PASS "judged from the staged golden-recipe sweep's own summaries (§D95, D1148)"
        else
            row deck "21-level crash-free + clean quit (staged release artifact)" FAIL "$bad bad:$badl"
        fi
    fi
    row deck "levelbench fps summary" INFO "D578 cadence / D583 SLOW lines in deck-<lvl>.txt"
}

case $MODE in
    win) gate_win;;
    deck) gate_deck;;
    mac) gate_mac; gate_mac_pixel;;
    # Print/write the by-eye checklist on its own, without burning a sweep: the record exists so
    # the maintainer can fill it before the gate is run (D1155).
    playtest) gate_playtest;;
    all) gate_win; gate_deck; gate_mac; gate_mac_pixel;;
esac

echo
echo "=== RELEASE GATE ($([ $DRY = 1 ] && echo dry-run || echo "$OUT")) ==="
printf '%-5s %-52s %-8s %s\n' PLAT CHECK RESULT NOTE
for r in "${ROWS[@]}"; do
    IFS='|' read -r a b c d <<<"$r"
    printf '%-5s %-52s %-8s %s\n' "$a" "$b" "$c" "$d"
done
if [ $FAILS = 0 ]; then echo "OVERALL: no failures"; else echo "OVERALL: $FAILS FAIL"; fi
if [ $PLAYTEST_DUE = 1 ]; then
    echo "PLAYTEST DUE: the rows above certify build identity, crash-freedom, clean exit, settings"
    echo "round-trip and pixel reproducibility only. Fill $OUT/playtest.txt"
    echo "(items + why: docs/dev/RELEASE-GATE.md, 'Human playtest pass') before calling this a release."
fi
[ $FAILS = 0 ]
