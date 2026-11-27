#!/usr/bin/env bash
#
# artifact_gates.sh — the per-ARTIFACT release tiers, in one repeatable command.
#
# release_gate.sh gates the GAME on each platform (pixel sweep, crash-free
# 21-level runs, clean quit). It has never gated the ARTIFACT: is this binary
# the tip it claims, is netplay absent from it, do its built-in selftests pass,
# does it refuse a cart that is not its region, and does it survive a 60 s soak.
# Those tiers existed only as one-off lane runners in gitignored scratch
# (scratch/out/rc-matrix-2026-10-24-line/m3run.sh, m3wrong.sh, m6soak.sh and the
# m1/m2 command transcripts in that day's MATRIX.md), which meant every RC
# matrix had to be reconstructed from memory. This script is that recipe
# promoted in-tree (D1153); it invents no new harness and reuses verify.sh's
# conventions (region table, staged work dir, pinned defaults-only ini, the
# canonical save, GE_QUITFRAME, the §D95 log naming).
#
#   tools_pc/artifact_gates.sh [--out DIR] [--platform win|linux|mac]
#                              [--region ntsc|pal|jpn|all]
#                              [--tier LIST] [--level NN] [--secs N]
#                              [--exe PATH] [--build-dir DIR] [--mods DIR]
#                              [--tip SHA]   (expected stamp when $ROOT is not a git checkout,
#                                             e.g. a test box's archive snapshot)
#
#   --tier LIST  comma-separated subset of:
#                  identity      exe --version must stamp the current tip
#                                (and must NOT be `unknown` -- D1150)
#                  leak          netplay/enet absent from the binary: string
#                                markers, `nm` symbols, and the build dir's
#                                .ninja_log unit count (§D83 item 1, D1055)
#                  selftest      boot the artifact with the built-in probes
#                                (portAddr, option tree, preset, wsreset-reset)
#                                and judge their verdict lines
#                  wrong-region  hand the artifact a cart that is NOT its build
#                                region, staged under its own expected filename,
#                                and require an explicit rejection (or the
#                                documented sibling-exe handoff) -- never a
#                                silent accept (D981 class)
#                  firstrun      D1236: a clean install of the PACKAGE (the
#                                --exe's folder, prepare-assets/ included) with
#                                only the ROM in data/: the shipped converter
#                                must generate the sidecars and the game boot
#                                with 0 [ERROR] and no crash
#                  mods          D1236/D1237: every patch in --mods DIR is put in
#                                data/mods/ of a package copy; the first launch
#                                must import all of them, then each mod must
#                                reach gameplay on --level with its texture table
#                                patched; a still per mod lands in --out
#                  soak          --secs N (default 60) crash-free run of --level
#                                (default 33 = Dam; pass --level 09 for Bunker 1), ended by TERM -> the
#                                port's orderly exit path (D534)
#                default: identity,leak,selftest
#   --region all  runs every region's conventional artifact (build-pc /
#                build-pc-pal / build-pc-jpn), one process at a time.
#   --exe PATH    gate an EXPLICIT artifact instead of the conventional path
#                (e.g. the bundled Linux binary staged for the Deck). Needs
#                --build-dir for the .ninja_log layer of the leak tier; without
#                it that layer is SKIPPED, not guessed.
#
# Nothing here builds anything: run ./build-pc.sh <romid> first (with `git` on
# PATH, or the stamp tier will read `unknown` -- D1150). Exit code 0 only if no
# tier FAILed; SKIPPED rows name their missing precondition and never read as
# PASS.
#
# Machine-agnostic by rule: no default path is machine-specific, and the PATH of
# the calling shell is used as-is.
#
# Environment knobs: GATES_NM=/path/to/nm (or objdump) when the calling shell has
# no symbol tool on PATH — without one the leak tier's SYMBOL layer is SKIPPED and
# the row says `symbols=SKIPPED(...)` instead of claiming a check it did not run.
# Git-Bash's default PATH has no nm/objdump; the MSYS2 MINGW64 shell does.
# RUN_WATCHDOG=N overrides the per-run wall watchdog (default 240 s).
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=""; PLATFORM=win; REGION=ntsc; TIERS="identity,leak,selftest"; LEVEL=33
SECS=60; EXE_OVERRIDE=""; BUILD_DIR_OVERRIDE=""; MODS_DIR=""; TIP_OVERRIDE=""

die() { echo "artifact_gates: $1" >&2; exit 2; }

while [ $# -gt 0 ]; do
    case $1 in
        --out) OUT=${2:-}; shift 2 ;;
        --platform) PLATFORM=${2:-}; shift 2 ;;
        --region) REGION=${2:-}; shift 2 ;;
        --tier|--tiers) TIERS=${2:-}; shift 2 ;;
        --level) LEVEL=${2:-}; shift 2 ;;
        --secs) SECS=${2:-}; shift 2 ;;
        --exe) EXE_OVERRIDE=${2:-}; shift 2 ;;
        --build-dir) BUILD_DIR_OVERRIDE=${2:-}; shift 2 ;;
        --mods) MODS_DIR=${2:-}; shift 2 ;;
        --tip) TIP_OVERRIDE=${2:-}; shift 2 ;;
        -h|--help) awk 'NR>1 && /^#/{print; next} NR>1{exit}' "$0"; exit 0 ;;
        *) die "unknown argument: $1" ;;
    esac
done

case "$PLATFORM" in win|linux|mac) : ;; *) die "--platform must be win, linux or mac" ;; esac
[ -n "$OUT" ] || OUT="$ROOT/scratch/artifact-gates-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT" || die "cannot create --out $OUT"

# --- run identity header (§D95): no gate result is readable without knowing
#     what produced it.
md5_of() {
    if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | cut -d' ' -f1
    elif command -v md5 >/dev/null 2>&1; then md5 -q "$1"
    elif command -v shasum >/dev/null 2>&1; then shasum "$1" | cut -d' ' -f1
    else echo ""; fi
}
TIP_SHA=$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo '?')
[ -n "$TIP_OVERRIDE" ] && TIP_SHA=$TIP_OVERRIDE
TIP_FULL=$(git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo '?')
TIP_BRANCH=$(git -C "$ROOT" rev-parse --abbrev-ref HEAD 2>/dev/null || echo '?')
DIRTY=$( [ -n "$(git -C "$ROOT" status --porcelain 2>/dev/null)" ] && echo dirty || echo clean)
TIP_DATE=$(date -u +%Y-%m-%dT%H:%M:%SZ)
{
    echo "== artifact gates: branch=$TIP_BRANCH tip=$TIP_SHA tree=$DIRTY date=$TIP_DATE"
    echo "== platform=$PLATFORM region=$REGION tiers=$TIERS level=$LEVEL secs=$SECS"
    echo "== out=$OUT"
} | tee "$OUT/header.txt"

ROWS=(); FAILS=0; SKIPS=0
row() { ROWS+=("$1|$2|$3|$4"); case $3 in FAIL) FAILS=$((FAILS+1));; SKIP) SKIPS=$((SKIPS+1));; esac; }
# `=` inside [ ] is plain string equality, not pattern matching: a `[ ",$TIERS," = *",x,"* ]`
# test is FALSE for every tier and the gate prints an empty table with totals 0.
have_tier() { case ",$TIERS," in *",$1,"*) return 0 ;; *) return 1 ;; esac; }
pad() { printf '%-13s %-11s %-7s %s' "$1" "$2" "$3" "$4"; }

# --- region table: read it out of verify.sh rather than copy it, so the gate
#     and the pixel gate cannot drift (same trick release_gate.sh uses).
read_region_table() {  # $1 = ntsc|pal|jpn -> sets REGION_ROMID REGION_FPS WIN_BUILD WIN_EXE
    # verify.sh aligns its case arms (`ntsc) …`, `pal)  …`), so match on any run
    # of spaces after the label — a fixed "one space" pattern silently finds
    # nothing for the padded arms and the caller reads that as "no region table".
    local r=$1 line
    line=$(grep -m1 -E "^[[:space:]]+$r\)[[:space:]]+REGION_ROMID=" "$ROOT/tools_pc/verify.sh" 2>/dev/null)
    [ -n "$line" ] || return 1
    line=$(printf '%s
' "$line" | sed -E 's/^[^)]*\)[[:space:]]*//; s/[[:space:]]*;;[[:space:]]*$//')
    eval "$line"
}

# --- staged work dir: identical staging to verify.sh's per-run isolation,
#     repeated per tier on purpose (a tier must not inherit another's state).
stage_workdir() {  # $1 = dir, $2 = romid, $3 = fps cap, $4 = exe (for sibling DLLs)
    local d=$1 romid=$2 fps=$3 exe=${4:-}
    mkdir -p "$d/data" || return 1
    for need in "ge007.$romid.z64" "pccg-$romid" "pcmodels-$romid"; do
        [ -e "$ROOT/data/$need" ] || { echo "  precond: $ROOT/data/$need missing" >&2; return 1; }
    done
    cp "$ROOT/data/ge007.$romid.z64" "$d/data/" || return 1
    cp -r "$ROOT/data/pccg-$romid" "$ROOT/data/pcmodels-$romid" "$d/data/" || return 1
    [ -f "$ROOT/tools_pc/golden/ge007.eep" ] || { echo "  precond: canonical save tools_pc/golden/ge007.eep missing (D529)" >&2; return 1; }
    cp "$ROOT/tools_pc/golden/ge007.eep" "$d/data/ge007.eep" || return 1
    printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\nFpsCap = %s\n' "$fps" > "$d/data/ge007.ini" || return 1
    if [ "$PLATFORM" = win ] && [ -n "$exe" ]; then
        for dl in SDL2.dll zlib1.dll libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll; do
            [ -e "$(dirname "$exe")/$dl" ] && cp "$(dirname "$exe")/$dl" "$d/" 2>/dev/null
        done
    fi
    # D1176: return explicitly. Without this the function's status is the status of
    # its LAST command, which is the optional `&& cp` above -- so on a freshly
    # configured build dir (no sibling DLLs: a plain ./build-pc.sh copies none) the
    # final test is false, stage_workdir returns 1, and the selftest and soak tiers
    # silently SKIP even though every copy succeeded. Measured at 1a2e9692:
    # selftest/soak SKIP "could not stage the work dir" with no stderr at all,
    # while the wrong-region tier (same staging, different last command) PASSED.
    # The tiers only appeared to work earlier because a stale build dir happened to
    # hold DLLs left by a previous bundle step.
    return 0
}

# run_staged DIR EXE ROMID FPS LEVEL RUNARGS...  -> $DIR/run.log, sets RC
# Caller exports the GE_* env it wants before calling (documented per tier).
run_staged() {
    local dir=$1 exe=$2 romid=$3 fps=$4 level=$5; shift 5
    ( cd "$dir" && exec "$exe" "-level_$level" "$@" ) > "$dir/run.log" 2>&1 &
    local p=$! i=0 wd=${RUN_WATCHDOG:-240}
    while [ $i -lt "$wd" ] && kill -0 $p 2>/dev/null; do sleep 1; i=$((i+1)); done
    RUN_STATE=ran
    if kill -0 $p 2>/dev/null; then
        kill -TERM $p 2>/dev/null
        local j=0; while kill -0 $p 2>/dev/null && [ $j -lt 20 ]; do sleep 1; j=$((j+1)); done
        if kill -0 $p 2>/dev/null; then kill -9 $p 2>/dev/null; RUN_STATE=hard-killed; else RUN_STATE=clean-after-TERM; fi
    else RUN_STATE=exited; fi
    wait $p 2>/dev/null; RC=$?
    RUN_WALL=$i
}

# --- tiers ------------------------------------------------------------------
tier_identity() {  # $1=region $2=exe $3=romid
    local reg=$1 exe=$2 romid=$3 log="$OUT/identity-$reg.txt"
    if [ ! -f "$exe" ]; then row "$reg" identity SKIP "no artifact at $exe (build it first)"; return; fi
    if [ ! -x "$exe" ]; then row "$reg" identity SKIP "$exe is not executable"; return; fi
    local md5 out stamp
    md5=$(md5_of "$exe")
    out=$("$exe" --version 2>&1 | tee "$log")
    stamp=$(printf '%s\n' "$out" | sed -n 's/^[[:space:]]*build[[:space:]]*:[[:space:]]*//p' | head -1)
    local romline; romline=$(printf '%s\n' "$out" | sed -n 's/^[[:space:]]*rom[[:space:]]*:[[:space:]]*//p' | head -1)
    if [ -z "$stamp" ]; then row "$reg" identity FAIL "--version prints no build stamp"; return; fi
    if [ "$stamp" = "unknown" ] || [ "$stamp" = "unknown (unknown)" ]; then
        row "$reg" identity FAIL "build stamp is 'unknown' -- the build shell had no git (D1150)"
        echo "  exe=$exe md5=$md5 stamp=$stamp rom=$romline" >> "$log"
        return
    fi
    case $stamp in
        "$TIP_SHA"*) : ;;
        *) row "$reg" identity FAIL "stamps $stamp, not the tip $TIP_SHA (rebuild at the tip; a stale configure-time VERSION_HASH is the D83 item 4 class)"
           echo "  exe=$exe md5=$md5 stamp=$stamp rom=$romline tip=$TIP_SHA" >> "$log"; return ;;
    esac
    [ "$romline" = "$romid" ] || { row "$reg" identity FAIL "rom field says '$romline', expected $romid"; echo "  exe=$exe md5=$md5 stamp=$stamp" >> "$log"; return; }
    # D1225: ELF static TLS comes out of every thread's stack on glibc; SDL2's
    # audio thread has a 64 KiB stack, so a large _Thread_local silently kills
    # Linux sound (pulseaudio/alsa). Fail an ELF whose PT_TLS exceeds 16 KiB.
    local tls=""
    if [ "$PLATFORM" = linux ] && command -v readelf >/dev/null 2>&1; then
        tls=$(readelf -lW "$exe" 2>/dev/null | awk '$1=="TLS"{print $6}' | head -1)
        if [ -n "$tls" ] && [ $((tls)) -gt 16384 ]; then
            row "$reg" identity FAIL "PT_TLS memsz $((tls)) B > 16 KiB: small-stack threads (SDL audio) fail to start (D1225)"
            echo "  exe=$exe md5=$md5 stamp=$stamp tls=$tls" >> "$log"; return
        fi
    fi
    row "$reg" identity PASS "stamp=$stamp rom=$romline md5=${md5:-?}${tls:+ tls=$((tls))B}"
    echo "  exe=$exe md5=$md5 stamp=$stamp rom=$romline tip=$TIP_SHA tree=$DIRTY" >> "$log"
}

tier_leak() {  # $1=region $2=exe $3=build dir (may be empty)
    local reg=$1 exe=$2 bdir=$3 log="$OUT/leak-$reg.txt" notes="" bad=0
    if [ ! -f "$exe" ]; then row "$reg" leak SKIP "no artifact at $exe"; return; fi
    {
        echo "== leak gate on $exe (md5 $(md5_of "$exe"))"
        echo "-- string markers (want 0; the xbla default-off tell wants >=1) --"
        for pat in netcoop GE_NETCOOP GE_ONLINE 'enet_' QoLGrateClip 'xbla: experimental importer off'; do
            printf '%-34s %s\n' "$pat" "$(grep -a -c -- "$pat" "$exe")"
        done
    } > "$log" 2>&1
    for pat in netcoop GE_NETCOOP GE_ONLINE 'enet_' QoLGrateClip; do
        n=$(grep -a -c -- "$pat" "$exe"); notes="$notes $pat=$n"
        [ "$n" = 0 ] || bad=$((bad+1))
    done
    n=$(grep -a -c -- 'xbla: experimental importer off' "$exe")
    [ "$n" -ge 1 ] || { bad=$((bad+1)); notes="$notes xbla-off-tell=$n(want>=1)"; }
    # Symbol layer. The loose `netplay`/`net` greps are deliberately NOT used:
    # they hit countsAsPenetration / s_netplaySession (§D83 false positives).
    # Symbol layer tool resolution: a plain `command -v nm` is FALSE in a shell
    # without binutils on PATH (Git-Bash's default PATH has no nm/objdump at
    # all), and the tier would then quietly claim PASS with no symbol layer.
    # GATES_NM=<path> names the tool explicitly; otherwise try the toolchain
    # names in order. A row that skipped the layer says so in its note.
    nmtool=""
    for cand in "${GATES_NM:-}" nm x86_64-w64-mingw32-nm llvm-nm objdump; do
        [ -n "$cand" ] || continue
        command -v "$cand" >/dev/null 2>&1 && { nmtool=$cand; break; }
    done
    if [ -n "$nmtool" ]; then
        case $nmtool in
            *objdump) "$nmtool" -t -T "$exe" > "$log.nm.all" 2>/dev/null ;;
            *) "$nmtool" -an "$exe" > "$log.nm.all" 2>/dev/null ;;
        esac
        grep -a -E 'enet_|en_net|net(ent|play|probe)|coop(mode|door|ai)|sha256_' "$log.nm.all" > "$log.nm.match" 2>/dev/null
        # tr: macOS wc pads its count ("       0"), which the = 0 string test reads as dirty (D1148 class).
        m=$(wc -l < "$log.nm.match" | tr -d "[:space:]"); t=$(wc -l < "$log.nm.all" | tr -d "[:space:]")
        echo "-- symbols ($nmtool): $t symbol lines, $m net/coop matches (want 0) --" >> "$log"
        notes="$notes symbol_matches=$m/${t} via=$nmtool"
        [ "$m" = 0 ] || bad=$((bad+1))
    else
        echo "-- symbols: no nm/objdump on PATH (layer SKIPPED -- run from the MSYS2 MINGW64 shell, or set GATES_NM=/path/to/nm) --" >> "$log"
        notes="$notes symbols=SKIPPED(no symbol tool on PATH)"
    fi
    if [ -n "$bdir" ] && [ -f "$bdir/.ninja_log" ]; then
        u=$(grep -icE 'port/src/net/|enet' "$bdir/.ninja_log"); tot=$(wc -l < "$bdir/.ninja_log" | tr -d "[:space:]")
        echo "-- ninja units: $u net/enet units of $tot (want 0) --" >> "$log"
        notes="$notes net_units=$u/${tot}"
        [ "$u" = 0 ] || bad=$((bad+1))
    else
        echo "-- ninja units: no $bdir/.ninja_log (layer SKIPPED; pass --build-dir for a prebuilt --exe) --" >> "$log"
        notes="$notes ninja_log=skipped"
    fi
    if [ "$bad" = 0 ]; then row "$reg" leak PASS "clean:${notes}"; else row "$reg" leak FAIL "$bad signal(s) dirty:${notes}"; fi
}

tier_selftest() {  # $1=region $2=exe $3=romid $4=fps
    local reg=$1 exe=$2 romid=$3 fps=$4 log="" dir bad=0 notes=""
    dir=$(mktemp -d "${TMPDIR:-/tmp}/gegates-selftest-$reg-XXXX") || { row "$reg" selftest SKIP "cannot make a work dir"; return; }
    if ! stage_workdir "$dir" "$romid" "$fps" "$exe"; then
        row "$reg" selftest SKIP "could not stage the work dir (see stderr)"; rm -rf "$dir"; return
    fi
    log="$OUT/selftest-$reg.log"
    RUN_WATCHDOG=240
    GE_PCDUMP="1440-1560:60" GE_QUITFRAME=1602 GE_INPUTSCRIPT="20:START" \
    GE_RSEED=0x0123456789abcdef GE_FAKE_DECK=0 GE_PERFSTAT=1 \
    GE_OPTIONTREEPROBE=1 GE_PRESETPROBE=1 GE_WSPROBE_RESET=1 \
    run_staged "$dir" "$exe" "$romid" "$fps" "$LEVEL"
    local rc=$RC
    cp "$dir/run.log" "$log" 2>/dev/null
    local port tree preset_bad preset_n ws err warn quit frames crash
    # Match the log lines the probes actually print (port/src/optionsoverlay.c),
    # not the C function names: the option-tree probe logs `GE_OPTIONTREEPROBE:
    # PASS`, the preset probe logs `GE_PRESETPROBE: … bad=0` plus a PASS/FAIL
    # verdict line. Grepping the internal names yields 0 and the tier then fails
    # an artifact whose probes all passed.
    port=$(grep -a -c 'portAddr: selftest ALL PASS' "$log" 2>/dev/null)
    tree=$(grep -a -c 'GE_OPTIONTREEPROBE: PASS' "$log" 2>/dev/null)
    tree_fail=$(grep -a -c 'GE_OPTIONTREEPROBE: FAIL' "$log" 2>/dev/null)
    preset_ok=$(grep -a -c 'GE_PRESETPROBE: PASS' "$log" 2>/dev/null)
    preset_fail=$(grep -a -c 'GE_PRESETPROBE: FAIL' "$log" 2>/dev/null)
    preset_n=$(grep -a -c 'GE_PRESETPROBE:' "$log" 2>/dev/null)
    ws=$(grep -a -c 'wsresetprobe:' "$log" 2>/dev/null)
    err=$(grep -a -c '\[ERROR' "$log" 2>/dev/null)
    warn=$(grep -a -c '\[WARN' "$log" 2>/dev/null)
    quit=$(grep -a -c 'quit requested' "$log" 2>/dev/null)
    frames=$(ls "$dir"/ppm/*.ppm 2>/dev/null | wc -l | tr -d "[:space:]")
    crash=$( [ -f "$dir/ge007.crash.log" ] && echo yes || echo no)
    notes="portAddr=${port:-0} optiontree=${tree:-0}/${tree_fail:-0} presetProbe=${preset_ok:-0}/${preset_fail:-0} (lines ${preset_n:-0}) wsresetprobe=${ws:-0} ERROR=${err:-0} WARN=${warn:-0} quit=${quit:-0} frames=${frames:-0} crash=$crash wall=${RUN_WALL}s rc=$rc state=$RUN_STATE"
    [ "${port:-0}" -ge 1 ] || bad=$((bad+1))
    [ "${tree:-0}" -ge 1 ] && [ "${tree_fail:-1}" = 0 ] || bad=$((bad+1))
    [ "${preset_ok:-0}" -ge 1 ] && [ "${preset_fail:-1}" = 0 ] || bad=$((bad+1))
    [ "${ws:-0}" -ge 6 ] || bad=$((bad+1))
    [ "${err:-1}" = 0 ] || bad=$((bad+1))
    [ "${quit:-0}" -ge 1 ] || bad=$((bad+1))
    [ "${frames:-0}" -ge 1 ] || bad=$((bad+1))
    [ "$crash" = no ] || bad=$((bad+1))
    [ "$RUN_STATE" = hard-killed ] && bad=$((bad+1))
    echo "selftest run: exe=$exe md5=$(md5_of "$exe") romid=$romid level=$LEVEL fpscap=$fps" > "$OUT/selftest-$reg.txt"
    echo "$notes" >> "$OUT/selftest-$reg.txt"
    if [ "$bad" = 0 ]; then row "$reg" selftest PASS "$notes"; else row "$reg" selftest FAIL "$bad check(s) failed: $notes"; fi
    rm -rf "$dir"
}

tier_wrongregion() {  # $1=region $2=exe $3=romid $4=fps
    local reg=$1 exe=$2 romid=$3 fps=$4 log probes="" ok=0 total=0
    if [ ! -f "$exe" ]; then row "$reg" wrong-region SKIP "no artifact at $exe"; return; fi
    for other in ntsc-final pal-final jpn-final; do
        [ "$other" = "$romid" ] && continue
        [ -e "$ROOT/data/ge007.$other.z64" ] || continue
        probes="$probes $other"
        local dir; dir=$(mktemp -d "${TMPDIR:-/tmp}/gegates-wrong-$reg-XXXX") || continue
        mkdir -p "$dir/data" || { rm -rf "$dir"; continue; }
        cp "$ROOT/data/ge007.$other.z64" "$dir/data/ge007.$romid.z64" || { rm -rf "$dir"; continue; }
        cp "$ROOT/tools_pc/golden/ge007.eep" "$dir/data/ge007.eep" || { rm -rf "$dir"; continue; }
        printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\nFpsCap = %s\n' "$fps" > "$dir/data/ge007.ini"
        if [ "$PLATFORM" = win ]; then
            for dl in SDL2.dll zlib1.dll libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll; do
                [ -e "$(dirname "$exe")/$dl" ] && cp "$(dirname "$exe")/$dl" "$dir/" 2>/dev/null
            done
        fi
        log="$OUT/wrong-region-$reg-$other.log"
        RUN_WATCHDOG=60
        GE_QUITFRAME=40 GE_INPUTSCRIPT="20:START" GE_FAKE_DECK=0 run_staged "$dir" "$exe" "$romid" "$fps" 33
        total=$((total+1))
        local tell frames; tell=""; frames=$(ls "$dir"/ppm/*.ppm 2>/dev/null | wc -l | tr -d "[:space:]")
        # run_staged writes the game log inside the staged work dir, which this
        # tier deletes after each probe: copy it out FIRST, or the tell greps read a
        # file that was never written and every probe reports "no tell" even though the
        # artifact rejected the cart (rc=1) -- a false FAIL on a healthy artifact.
        cp "$dir/run.log" "$log" 2>/dev/null
        # Tell vocabulary from port/src/romdata.c: the explicit region rejection
        # ("the ROM on disk is %s; this executable is %s"), the header check
        # ("country byte at 0x3E is %c, expected %c"), the sibling-exe handoff.
        # A silent accept has none of these.
        tell=$(grep -a -m3 -E 'ROM on disk is|country byte|rejected|relaunch' "$log" 2>/dev/null | tr '\n' '|')
        echo "probe: exe=$exe built=$romid staged=ge007.$other.z64 rc=$RC state=$RUN_STATE wall=${RUN_WALL}s frames=${frames:-0}" > "$OUT/wrong-region-$reg-$other.txt"
        echo "tell: ${tell:-<none>}" >> "$OUT/wrong-region-$reg-$other.txt"
        if [ -n "$tell" ]; then ok=$((ok+1)); else echo "  NO rejection tell" >> "$OUT/wrong-region-$reg-$other.txt"; fi
        rm -rf "$dir"
    done
    if [ "$total" = 0 ]; then row "$reg" wrong-region SKIP "no foreign ROM staged (data/ge007.*.z64 missing)"; return; fi
    if [ "$ok" = "$total" ]; then row "$reg" wrong-region PASS "$ok/$total rejected: $probes"
    else row "$reg" wrong-region FAIL "$ok/$total rejected: $probes (a silent accept is a D981 class bug)"; fi
}

tier_soak() {  # $1=region $2=exe $3=romid $4=fps
    local reg=$1 exe=$2 romid=$3 fps=$4 dir bad=0 notes=""
    if [ ! -f "$exe" ]; then row "$reg" soak SKIP "no artifact at $exe"; return; fi
    dir=$(mktemp -d "${TMPDIR:-/tmp}/gegates-soak-$reg-XXXX") || { row "$reg" soak SKIP "cannot make a work dir"; return; }
    if ! stage_workdir "$dir" "$romid" "$fps" "$exe"; then
        row "$reg" soak SKIP "could not stage the work dir (see stderr)"; rm -rf "$dir"; return
    fi
    # No GE_QUITFRAME here on purpose: the soak is ended by TERM at --secs, which
    # the port turns into its orderly exit path (D534). Nothing is hard-killed.
    RUN_WATCHDOG=$((SECS + 30))
    GE_INPUTSCRIPT="20:START" GE_RSEED=0x012345789abcdef GE_FAKE_DECK=0 GE_PERFSTAT=1 \
    run_staged "$dir" "$exe" "$romid" "$fps" "$LEVEL"
    cp "$dir/run.log" "$OUT/soak-$reg.log" 2>/dev/null
    local log="$OUT/soak-$reg.log" err warn crash frame
    err=$(grep -a -c '\[ERROR' "$log" 2>/dev/null); warn=$(grep -a -c '\[WARN' "$log" 2>/dev/null)
    crash=$( [ -f "$dir/ge007.crash.log" ] && echo yes || echo no)
    frame=$(grep -a -o 'frame=[0-9]*' "$log" 2>/dev/null | sed 's/frame=//' | sort -n | tail -1)
    notes="wall=${RUN_WALL}s level=$LEVEL max_frame=${frame:-0} ERROR=${err:-0} WARN=${warn:-0} crash=$crash state=$RUN_STATE rc=$RC"
    [ "${err:-1}" = 0 ] || bad=$((bad+1))
    [ "$crash" = no ] || bad=$((bad+1))
    [ "$RUN_STATE" != hard-killed ] || bad=$((bad+1))
    [ "${frame:-0}" -ge 1 ] || bad=$((bad+1))
    echo "soak run: exe=$exe md5=$(md5_of "$exe") romid=$romid $notes" > "$OUT/soak-$reg.txt"
    if [ "$bad" = 0 ]; then row "$reg" soak PASS "$notes"; else row "$reg" soak FAIL "$bad check(s) failed: $notes"; fi
    rm -rf "$dir"
}

# --- package tiers (D1236): they run the PACKAGE as a player gets it -- the
#     exe's folder with prepare-assets/ beside it -- because the frozen
#     converter is only ever exercised there. Every other tier stages
#     pre-converted sidecars and never runs it, which is how a converter that
#     could not import a single mod shipped in v0.7.0.
stage_package() {  # $1 = dir, $2 = exe -> copies the package (minus data/) into dir
    local d=$1 pkg f
    pkg=$(dirname "$2")
    [ -d "$pkg/prepare-assets" ] || return 1
    mkdir -p "$d/data" || return 1
    for f in "$pkg"/*; do
        [ "$(basename "$f")" = data ] && continue
        cp -R "$f" "$d/" || return 1
    done
    return 0
}

tier_firstrun() {  # $1=region $2=exe $3=romid $4=fps
    local reg=$1 exe=$2 romid=$3 fps=$4 dir bad=0 notes log err crash
    if [ ! -f "$exe" ]; then row "$reg" firstrun SKIP "no artifact at $exe"; return; fi
    [ -e "$ROOT/data/ge007.$romid.z64" ] || { row "$reg" firstrun SKIP "data/ge007.$romid.z64 missing"; return; }
    dir=$(mktemp -d "${TMPDIR:-/tmp}/gegates-first-$reg-XXXX") || { row "$reg" firstrun SKIP "cannot make a work dir"; return; }
    if ! stage_package "$dir" "$exe"; then
        row "$reg" firstrun SKIP "no prepare-assets/ beside $exe (not a package)"; rm -rf "$dir"; return
    fi
    cp "$ROOT/data/ge007.$romid.z64" "$dir/data/"
    printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\nFpsCap = %s\n' "$fps" > "$dir/data/ge007.ini"
    RUN_WATCHDOG=300
    GE_QUITFRAME=200 GE_INPUTSCRIPT="20:START" GE_FAKE_DECK=0 GE_NOMSGBOX=1 \
    run_staged "$dir" "$dir/$(basename "$exe")" "$romid" "$fps" 33
    log="$OUT/firstrun-$reg.log"
    cp "$dir/data/ge007.log" "$log" 2>/dev/null || cp "$dir/run.log" "$log"
    err=$(grep -a -c '\[ERROR' "$log" 2>/dev/null)
    crash=$( [ -f "$dir/ge007.crash.log" ] && echo yes || echo no)
    grep -a -q 'sidecars generated' "$log" || bad=$((bad+1))
    { [ -f "$dir/data/pcmodels-$romid/pcmodels.bin" ] && [ -f "$dir/data/pccg-$romid/pccg.bin" ]; } || bad=$((bad+1))
    [ "${err:-1}" = 0 ] || bad=$((bad+1))
    [ "$crash" = no ] || bad=$((bad+1))
    [ "$RUN_STATE" = exited ] || bad=$((bad+1))
    notes="pcmodels=$(md5_of "$dir/data/pcmodels-$romid/pcmodels.bin" | cut -c1-8) pccg=$(md5_of "$dir/data/pccg-$romid/pccg.bin" | cut -c1-8) ERROR=${err:-?} crash=$crash state=$RUN_STATE rc=$RC wall=${RUN_WALL}s"
    if [ "$bad" = 0 ]; then row "$reg" firstrun PASS "$notes"; else row "$reg" firstrun FAIL "$bad check(s) failed: $notes"; fi
    rm -rf "$dir"
}

tier_mods() {  # $1=region $2=exe $3=romid $4=fps
    local reg=$1 exe=$2 romid=$3 fps=$4 dir stg n=0 ok=0 bad=0 notes="" m name log why imp
    if [ ! -f "$exe" ]; then row "$reg" mods SKIP "no artifact at $exe"; return; fi
    if [ -z "$MODS_DIR" ] || [ ! -d "$MODS_DIR" ]; then row "$reg" mods SKIP "no --mods DIR (patches to import)"; return; fi
    dir=$(mktemp -d "${TMPDIR:-/tmp}/gegates-mods-$reg-XXXX") || { row "$reg" mods SKIP "cannot make a work dir"; return; }
    if ! stage_package "$dir" "$exe"; then
        row "$reg" mods SKIP "no prepare-assets/ beside $exe (not a package)"; rm -rf "$dir"; return
    fi
    stg=$(mktemp -d "${TMPDIR:-/tmp}/gegates-modsd-XXXX")
    if ! stage_workdir "$stg" "$romid" "$fps" ""; then
        row "$reg" mods SKIP "could not stage ROM + sidecars"; rm -rf "$dir" "$stg"; return
    fi
    cp -R "$stg/data/." "$dir/data/"
    rm -rf "$stg"
    mkdir -p "$dir/data/mods"
    for m in "$MODS_DIR"/*; do
        case "$m" in
            *.xdelta|*.vcdiff|*.bps|*.ips|*.z64|*.zip|*.7z) cp "$m" "$dir/data/mods/" && n=$((n+1)) ;;
        esac
    done
    if [ "$n" = 0 ]; then row "$reg" mods SKIP "no patch files in $MODS_DIR"; rm -rf "$dir"; return; fi
    RUN_WATCHDOG=600
    GE_QUITFRAME=100 GE_INPUTSCRIPT="20:START" GE_FAKE_DECK=0 GE_NOMSGBOX=1 \
    run_staged "$dir" "$dir/$(basename "$exe")" "$romid" "$fps" 33
    log="$OUT/mods-$reg-import.log"
    cp "$dir/data/ge007.log" "$log" 2>/dev/null
    if ! grep -a -q "import scan done ($n of $n imported)" "$log"; then
        imp=$(grep -a -o 'import scan done ([0-9]* of [0-9]* imported)' "$log" | tail -1)
        row "$reg" mods FAIL "import: '${imp:-no import scan line}', expected $n of $n; see $log"
        rm -rf "$dir"; return
    fi
    for name in $(ls "$dir/data/mods"); do
        [ -f "$dir/data/mods/$name/IMPORT.txt" ] || continue
        mkdir -p "$OUT/mods-$reg-$name"
        RUN_WATCHDOG=300
        GE_SHOTGAME=1 GE_SHOTHUD=120 GE_SHOTGAMEMAX=6000 GE_QUITFRAME=9000 GE_SHOTOUT="$OUT/mods-$reg-$name" \
        GE_FAKE_DECK=0 GE_NOMSGBOX=1 \
        run_staged "$dir" "$dir/$(basename "$exe")" "$romid" "$fps" "$LEVEL" --mod "$name"
        log="$OUT/mods-$reg-$name.log"
        cp "$dir/data/ge007.log" "$log" 2>/dev/null
        why=""
        grep -a -q 'gameplay began' "$log" || why="$why no-gameplay"
        [ -f "$OUT/mods-$reg-$name/hud.png" ] || why="$why no-still"
        grep -a -q -E 'FATAL|Crashed' "$log" && why="$why crash"
        if grep -q '^textures: yes' "$dir/data/mods/$name/IMPORT.txt" && ! grep -a -q 'texture table patched' "$log"; then
            why="$why textures-not-patched"
        fi
        [ "$RUN_STATE" = exited ] || why="$why state=$RUN_STATE"
        if [ -z "$why" ]; then ok=$((ok+1)); notes="$notes $name:ok"; else bad=$((bad+1)); notes="$notes $name:FAIL($why)"; fi
    done
    if [ "$bad" = 0 ] && [ "$ok" -gt 0 ]; then row "$reg" mods PASS "imported $n/$n; level $LEVEL:$notes"
    else row "$reg" mods FAIL "imported $n/$n; level $LEVEL:$notes"; fi
    rm -rf "$dir"
}

# --- drive ------------------------------------------------------------------
REGIONS=$REGION
[ "$REGION" = all ] && REGIONS="ntsc pal jpn"
for reg in $REGIONS; do
    read_region_table "$reg" || die "no region table for '$reg' in tools_pc/verify.sh"
    if [ -n "$BUILD_DIR_OVERRIDE" ]; then BUILD_DIR=$BUILD_DIR_OVERRIDE; else BUILD_DIR=$WIN_BUILD; fi
    # mac: the arm64 build names follow CMake's BIN_NAME (ge007[.pal|.jpn].aarch64)
    # in per-region build dirs build-mac / build-mac-pal / build-mac-jpn.
    case "$PLATFORM" in
        win) EXE_DEFAULT="$ROOT/$BUILD_DIR/$WIN_EXE" ;;
        mac) case "$reg" in ntsc) EXE_DEFAULT="$ROOT/build-mac/ge007.aarch64" ;;
                            *) EXE_DEFAULT="$ROOT/build-mac-$reg/ge007.$reg.aarch64" ;; esac ;;
        *) EXE_DEFAULT="$ROOT/build-linux/ge007.x86_64" ;;
    esac
    EXE=${EXE_OVERRIDE:-$EXE_DEFAULT}
    # D1178: canonicalize --exe against $ROOT. run_staged() cd's into the staging
    # dir before exec, so a relative --exe resolves there, not here: identity and
    # leak (which read the file in place) PASS while selftest and soak come back
    # rc=127 — a false FAIL written against a good artifact. Absolute POSIX and
    # Windows drive-letter forms are left alone (`/*` and `?:*` cover /x/y and
    # C:/x or C:\x; a UNC --exe is not a supported artifact location).
    case "$EXE" in
        /*|?:*) ;;
        *) EXE="$ROOT/$EXE" ;;
    esac
    echo "-- region $reg: exe=$EXE build-dir=$BUILD_DIR romid=$REGION_ROMID fpscap=$REGION_FPS"
    # D1240: --build-dir is documented as the way to feed the leak tier's ninja
    # layer for a prebuilt --exe, but the call prefixed $ROOT unconditionally, so an
    # absolute --build-dir resolved to garbage and the layer read `skipped` on a box
    # that had the log right there. Same canonicalization rule as --exe above.
    case "$BUILD_DIR" in
        /*|?:*) BDIR=$BUILD_DIR ;;
        *) BDIR=$ROOT/$BUILD_DIR ;;
    esac
    echo "-- region $reg: exe=$EXE build-dir=$BDIR romid=$REGION_ROMID fpscap=$REGION_FPS"
    have_tier identity && tier_identity "$reg" "$EXE" "$REGION_ROMID"
    have_tier leak && tier_leak "$reg" "$EXE" "$BDIR"
    have_tier selftest && tier_selftest "$reg" "$EXE" "$REGION_ROMID" "$REGION_FPS"
    have_tier wrong-region && tier_wrongregion "$reg" "$EXE" "$REGION_ROMID" "$REGION_FPS"
    have_tier firstrun && tier_firstrun "$reg" "$EXE" "$REGION_ROMID" "$REGION_FPS"
    have_tier mods && tier_mods "$reg" "$EXE" "$REGION_ROMID" "$REGION_FPS"
    have_tier soak && tier_soak "$reg" "$EXE" "$REGION_ROMID" "$REGION_FPS"
done

echo
echo "== ARTIFACT GATES: branch=$TIP_BRANCH tip=$TIP_SHA date=$TIP_DATE"
{ echo "== branch=$TIP_BRANCH tip=$TIP_SHA tree=$DIRTY date=$TIP_DATE platform=$PLATFORM region=$REGION tiers=$TIERS";
  for r in "${ROWS[@]}"; do IFS='|' read -r a b c d <<< "$r"; pad "$a" "$b" "$c" "$d"; echo; done
} | tee "$OUT/GATES.txt"
echo
echo "== totals: PASS=$(printf '%s\n' "${ROWS[@]}" | grep -c '|PASS|') FAIL=$FAILS SKIP=$SKIPS"
echo "== logs: $OUT"
[ "$FAILS" = 0 ] || exit 1
