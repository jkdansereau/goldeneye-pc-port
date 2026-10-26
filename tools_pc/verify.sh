#!/bin/bash
# verify.sh — one command -> one machine-readable verdict (speed-ups plan Step 2).
#
# Wraps the manual recipe every session was re-deriving by hand (build,
# 640x480 ini pin, GE_PCDUMP capture, crash-symbolication, pixcount,
# framediff): see docs/dev/notes/AGENTIC-SPEEDUPS-PLAN.md Step 2 / N6.
#
# Usage:
#   (no arguments)               prints this usage and EXITS 1 (D529: a no-arg
#                                run must never read as a green verdict)
#   verify.sh <level>            single level: name (dam, bunker1, "surface 1")
#                                 or -level_XX number (09, 33, ...)
#   verify.sh sweep [subset]     all 21 solo levels, or SWEEP_LEVELS-style
#                                 "name:XX name:XX ..." subset
#   verify.sh parity <level> --against <dir>
#                                 framediff this platform's capture against a
#                                 capture directory from the other platform
#                                 (there is no cross-OS launch here — feed it
#                                 a directory of PPMs/PNGs pulled off that box)
#
# Options:
#   --platform win|linux|deck
#                          default: autodetect via `uname -s`. `deck` (Steam
#                          Deck) behaves like linux (build-linux/ge007.x86_64)
#                          but its goldens live in tools_pc/golden/<level>/deck/
#                          (per-level pixel limits = the linux ones for now).
#   -j N                   sweep only: run up to N levels concurrently (default
#                          1). Every level runs in its OWN temp work dir (own
#                          data/ copy + ini + canonical save + ppm/), so
#                          concurrent runs cannot clobber each other and the
#                          repo's data/ is only ever READ (never pinned or
#                          modified). Verdicts print in level order. Each game
#                          quits via GE_QUITFRAME (never hard-killed). PIXEL
#                          RESULTS ASSUME EACH INSTANCE HOLDS 60 fps (D117: the
#                          intro flyby is wall-clock paced): a gate VERDICT
#                          is -j 1 with the GPU idle (no local LLM loaded);
#                          -j 2+ is a coverage smoke test only (pacing drift
#                          gives false REGRESSION rows, D966 class). Confirm
#                          any REGRESSION with a single-level rerun. Name
#                          sweep logs with branch, tip sha, exe md5 and date.
#   --dump lo-hi:step      GE_PCDUMP window (default: 900-1500:300, the golden
#                          capture window for every level and both modes)
#   --script "..."         GE_INPUTSCRIPT (default "20:START": skip the intro
#                          flyby so frame 900+ is settled gameplay)
#   --region ntsc|pal|jpn  Which REGION's artifact is gated (default ntsc, i.e.
#                          today's behaviour unchanged). pal/jpn gate the RC
#                          region artifacts: build dir build-pc-pal / build-pc-jpn,
#                          exe ge007.pal.x86_64.exe / ge007.jpn.x86_64.exe, that
#                          region's ROM + sidecars staged in each run's work dir,
#                          and the region-variant golden set <platform>-<region>
#                          (tools_pc/golden/<level>/win-pal/). A region golden is
#                          NEVER compared against an NTSC golden: PAL runs the sim
#                          at 50 Hz, so the same stem is a different game state
#                          (D1129). Windows only for now — a non-ntsc region with
#                          --platform linux|deck is refused, not guessed at.
#   --exe PATH             PREBUILT-BINARY MODE (D1136): gate an existing binary
#                          instead of building one, for a box with no compiler
#                          (the Steam Deck runs a bundled artifact built in an
#                          older-glibc WSL — §D94). PATH may be absolute or
#                          repo-relative. It (a) skips the build-dir check AND
#                          cmake --build entirely, (b) still validates
#                          --platform/--region (and refuses a Windows .exe under
#                          --platform linux|deck, or an extension-less binary
#                          under --platform win — the gate never guesses which
#                          artifact it was handed), (c) still fails CLOSED on the
#                          D1129 ROMID/region guard: with no CMakeCache the romid
#                          comes from GE_ROMID (default ntsc-final) and a value
#                          that contradicts --region is an error, never a guess,
#                          (d) stages the identical work dir / pinned ini /
#                          canonical eep / per-level windows, and (e) stamps the
#                          exe path + its md5 into the run banner, every verdict
#                          line and the --json object (fields "exe", "exe_md5").
#                          A missing/non-executable PATH exits 2 — there is no
#                          fallback to a build or to the default exe path.
#   --no-build             same as --exe but uses the platform's conventional exe
#                          path (build-pc/…exe, build-linux/ge007.x86_64): for a
#                          stripped copy that already has the artifact on disk.
#                          Still validates the exe exists, still fails closed.
#                          Nothing else changes; without either flag this tool
#                          behaves exactly as before.
#
# Golden recipe (2026-10-02 re-base): 640x480 defaults-only ini, GE_RSEED pinned
# (GOLDEN_SEED below), GE_INPUTSCRIPT "20:START", GE_PCDUMP 900-1500:300,
# goldens in tools_pc/golden/<level>/<platform>/. See tools_pc/golden/README.md.
#   --json                 also emit one JSON object (or array, for sweep) to
#                          stdout: {level, platform, region, status, frames,
#                          worst_cell, crash_sym}
#   --require-refresh N    D1152: fail the gate CLOSED if a run latches a panel
#                          mode other than N Hz. The exact-frame gate is only
#                          reproducible in the regime its goldens were harvested
#                          in (Windows: 120 Hz measured; at 60 Hz the same exe +
#                          level + seed lands on one of several discrete states,
#                          so a REGRESSION row there is not evidence). Opt-in: a
#                          host whose golden regime is unknown gates as before.
#   --keep-caps DIR        copy each level's captured ppm/ + run.log into
#                          DIR/<level>/ before the gate deletes its temp work
#                          dir. The gate normally throws the captures away, so
#                          every question that needs the frames themselves
#                          (a REGRESSION to look at, a readback-source A/B, a
#                          Deck level that captured nothing) currently has to be
#                          re-run to get them back (D1139).
#   --against DIR          parity mode only: the other platform's capture dir

# Update (D521, P7): the linux pixcount/framediff skip is driver-conditional,
# not platform-conditional -- see the GLX_RENDERER probe below. On a box with a
# real GL driver the full pixel gate runs on linux, so a linux verdict is
# directly comparable to the win/ goldens (same recipe, same stems).
#
# Status values: PASS | CRASH | NO-FRAMES | STALLED | REGRESSION
# (STALLED is this tool's extension of the plan's 4-value enum — see
# level_sweep.sh's D117/D134 note: a level that renders a few frames then
# stops moving is a load-sensitivity flake, not a real pass or fail.)
#
# Known limitation (N6 / M-48) — REVISED D521: GE_PCDUMP reads back black
# frames on llvmpipe/WSLg (a glReadPixels tooling bug, not a render bug —
# the live window renders fine). That is a property of the GL *driver*, not
# of the platform, so the skip below is driver-conditional: a `glxinfo -B`
# renderer probe sets LINUX_SOFTWARE_GL and only a software renderer
# (llvmpipe/softpipe/swrast/dynrecomp) skips pixcount/framediff. The probe
# FAILS CLOSED: glxinfo absent, a non-zero exit, no renderer line, or an
# unknown sentinel all keep the old skip, and the NOTE text is unchanged,
# so an unknown box behaves exactly as before. On a real GL driver the
# full pixel gate runs on linux and a linux verdict is directly comparable
# to the win/ goldens (same recipe, same stems).
#
# Cross-platform golden rule (D521): a fixed frame stem is only comparable
# across platforms at settled gameplay. The intro flyby is wall-clock paced
# (D117) while the capture harness steps SIM frames — GE_PCDUMP and GE_QUITFRAME
# both key off `frames` (port/src/video.c:1406, ++frames in videoEndFrame()),
# which advances once per portRenderGfxTask() (port/src/libultra.c:1256), i.e.
# once per retrace actually consumed by __scMain (dropped retraces at
# port/src/libultra.c:753 never reach the game). A box that cannot hold 60 fps
# therefore settles the flyby at a different frame: pick stems past the slowest
# platform's settle point, or report in-flyby stems as a scene offset and never
# gate on them (P7: Dam frame 900 linux-vs-win = 92.863% over tol 2, phash 83).
#
# Status values: PASS | CRASH | NO-FRAMES | STALLED | REGRESSION
set -u
cd "$(dirname "$0")/.."
ROOT="$(pwd)"

# --- arg parsing -------------------------------------------------------------
MODE=""; LEVEL_ARG=""; PLATFORM=""; DUMP=""; SCRIPT="20:START"; JSON=0; AGAINST=""; JOBS=1; REGION=ntsc
NO_BUILD=0; PREBUILT_EXE=""; PREBUILT_EXE_ABS=""; EXE_MD5=""
REQUIRE_REFRESH=""          # D1152: fail closed if a run latched another panel mode
WIN_GOLDEN_REFRESH=120      # measured reproducible regime for the Windows goldens
GOLDEN_DUMP="900-1500:300"
USER_DUMP=0; USER_SCRIPT=0
# Per-level golden recipe overrides: Cuba is the ending cutscene + credits (it
# drops back to the boot screens before frame 1200, and START would skip it),
# so it captures the cutscene itself with no input.
golden_dump_for()   { case "$1" in cuba) echo "300-900:300" ;; dam) echo "1500-1700:100" ;; frigate|surface2|streets|depot|cradle) echo "1000-1400:200" ;; *) echo "$GOLDEN_DUMP" ;; esac; }
# D522 re-base (2026-10-05): the 900 stem is NOT settled gameplay on every level.
# Measured on this build with honest sequential passes: at 900 the per-pixel limit
# fails on Surface 2 / Streets / Depot / Cradle / Frigate, and Dam's 900 is still
# inside the flyby. Those six levels capture their window later, where three
# independent runs agree within tol 2 (frigate + the four: 1000/1200/1400 all
# 0.000% max-pair; Dam needed 1500-1700 — its 1200 agreed on two runs then
# diverged 5.761% on a third, and 1600 keeps ~40 moving pixels at 0.013%).
# framediff walks the CANDIDATE frames, so a sweep's --dump must hit the golden
# stems exactly -- never widen a stride. Windows live here so golden/README.md
# and both platforms stay in sync.
# Second tier: per-pixel (framediff --exact) limit, % of pixels over a
# per-channel tolerance of 2. Measured 2026-10-02 run to run (21 levels x 2
# captures): <= 0.57% everywhere except Jungle 1.75% / Surface 2 2.33% (moving
# foliage/fog) and Cuba 36% (cutscene animation timing; structural tier only).
# A global texture-filter change measured 22% on Dam, so 1% leaves ~2x margin
# over the noise and still catches whole-frame render changes.
golden_tolpct_for() { case "$1" in cuba) echo "" ;; jungle|surface2) echo "3.0" ;; *) echo "1.0" ;; esac; }
golden_script_for() { case "$1" in cuba) echo "1:SNONE" ;; *) echo "20:START" ;; esac; }
# D532: the seed is PINNED, not env-overridable -- a stray GE_RSEED in the
# environment used to silently re-seed the gate (frames shift -> spurious
# verdicts). Warn and ignore it.
GOLDEN_SEED=0x0123456789abcdef
if [ -n "${GE_RSEED:-}" ] && [ "$GE_RSEED" != "$GOLDEN_SEED" ]; then
  echo "warning: ignoring GE_RSEED=$GE_RSEED from the environment; the golden gate uses its pinned seed $GOLDEN_SEED (D532)" >&2
fi
POSARGS=()
while [ $# -gt 0 ]; do
  case "$1" in
    --platform) PLATFORM="$2"; shift 2 ;;
    --region)   REGION="$2"; shift 2 ;;
    -j)         JOBS="$2"; shift 2 ;;
    -j[0-9]*)   JOBS="${1#-j}"; shift ;;
    --dump)     DUMP="$2"; USER_DUMP=1; shift 2 ;;
    --script)   SCRIPT="$2"; USER_SCRIPT=1; shift 2 ;;
    --against)  AGAINST="$2"; shift 2 ;;
    --exe)      NO_BUILD=1; PREBUILT_EXE="$2"; shift 2 ;;
    --no-build) NO_BUILD=1; shift ;;
    --json)     JSON=1; shift ;;
    --require-refresh) REQUIRE_REFRESH=${2:-}; shift 2 ;;
    --keep-caps) KEEP_CAPS="$2"; shift 2 ;;
    -h|--help)  sed -n '2,95p' "$0"; exit 0 ;;
    *)          POSARGS+=("$1"); shift ;;
  esac
done
set -- "${POSARGS[@]:-}"
case "$JOBS" in ''|*[!0-9]*|0) echo "error: -j needs a positive integer (got '$JOBS')" >&2; exit 2 ;; esac

# --- prebuilt-binary mode: resolve + validate --exe up front (D1136) -----
# Validated BEFORE the mode dispatch so a bad artifact path is the error you
# see, and so no mode can ever reach the build step with a bogus artifact.
if [ -n "$PREBUILT_EXE" ]; then
  if [ -f "$PREBUILT_EXE" ]; then PREBUILT_EXE_ABS="$PREBUILT_EXE"
  elif [ -f "$ROOT/$PREBUILT_EXE" ]; then PREBUILT_EXE_ABS="$ROOT/$PREBUILT_EXE"
  else
    echo "error: --exe '$PREBUILT_EXE' is not an existing file (absolute or repo-relative)" >&2
    echo "  prebuilt mode NEVER falls back to a build or to the default exe path (D1136)" >&2
    exit 2
  fi
  if [ ! -x "$PREBUILT_EXE_ABS" ]; then
    echo "error: --exe '$PREBUILT_EXE_ABS' is not executable (chmod +x the artifact;" >&2
    echo "  a non-executable binary is a gate FAIL, never a reason to build one)" >&2
    exit 2
  fi
fi

case "${1:-}" in
  sweep)  MODE=sweep; shift; SWEEP_SUBSET="${*:-}" ;;
  parity) MODE=parity; LEVEL_ARG="${2:-}"; shift 2 2>/dev/null || true ;;
  -h)     sed -n '2,88p' "$0"; exit 0 ;;
  "")
    # D529 never-do 4: a no-arg run must NEVER look like a green verdict. It
    # prints the usage and exits NON-zero (2026-10-05: a no-arg pair was
    # cited as a "double-green" 21/21 because it exited 0).
    sed -n '2,88p' "$0"
    echo "error: no mode given -- a sweep is 'verify.sh sweep', one level is 'verify.sh <level>' (never cite a no-arg run as a gate result; D529)" >&2
    exit 1 ;;
  *)      MODE=single; LEVEL_ARG="$1" ;;
esac

if [ -z "$PLATFORM" ]; then
  case "$(uname -s)" in
    Linux*)  PLATFORM=linux ;;
    *)       PLATFORM=win ;;
  esac
fi

case "$PLATFORM" in win|linux|deck) ;; *) echo "error: --platform must be win, linux or deck (got '$PLATFORM')" >&2; exit 2 ;; esac
case "$REGION" in ntsc|pal|jpn) ;; *) echo "error: --region must be ntsc, pal or jpn (got '$REGION')" >&2; exit 2 ;; esac
# Region artifacts of the v0.7.0 RC build matrix (D1129): each region has its own
# build dir, exe name and romid, so the gate names all three instead of assuming
# the NTSC line.
case "$REGION" in
  ntsc) REGION_ROMID=ntsc-final; REGION_FPS=60; WIN_BUILD=build-pc;     WIN_EXE=ge007.x86_64.exe ;;
  pal)  REGION_ROMID=pal-final;  REGION_FPS=50; WIN_BUILD=build-pc-pal; WIN_EXE=ge007.pal.x86_64.exe ;;
  jpn)  REGION_ROMID=jpn-final;  REGION_FPS=60; WIN_BUILD=build-pc-jpn; WIN_EXE=ge007.jpn.x86_64.exe ;;
esac
if [ "$PLATFORM" = win ]; then
  BUILD_DIR=$WIN_BUILD
  EXE="$ROOT/$BUILD_DIR/$WIN_EXE"
  export PATH="/c/msys64/mingw64/bin:$PATH"   # addr2line + runtime DLLs
else
  if [ "$REGION" != ntsc ]; then
    echo "error: --region $REGION is Windows-only today (no build-$REGION convention for" >&2
    echo "  $PLATFORM); gate the $REGION artifact on Windows, or capture a $PLATFORM-$REGION golden set" >&2
    echo "  on that box first (tools_pc/capture_p7.sh -p $PLATFORM-$REGION -e <exe>)." >&2
    exit 2
  fi
  BUILD_DIR=build-linux
  EXE="$ROOT/build-linux/ge007.x86_64"
fi
if [ "$NO_BUILD" = 1 ] && [ -n "$PREBUILT_EXE" ]; then EXE="$PREBUILT_EXE_ABS"; fi
# Fail-closed artifact/platform guard (D1136): in prebuilt mode the gate is
# handed a binary by path and must not guess what it is. A Windows .exe handed
# to --platform linux|deck (or an extension-less ELF handed to --platform win)
# would gate the wrong artifact against the wrong goldens. The conventional
# paths above already satisfy this, so a normal run is unaffected.
case "$PLATFORM" in
  win) case "$EXE" in
         *.exe) ;;
         *) echo "error: --platform win with a non-.exe artifact ('$EXE'): the gate will not" >&2
            echo "  guess whether this is a Windows build (D1136 prebuilt mode)" >&2; exit 2 ;;
       esac ;;
  linux|deck) case "$EXE" in
         *.exe) echo "error: --platform $PLATFORM with a Windows .exe artifact ('$EXE'): a" >&2
            echo "  Deck/Linux gate needs the Linux build (bundle-linux.sh output; D1136)" >&2; exit 2 ;;
        esac ;;
esac
# Golden set name: the NTSC sets keep their existing names (win/ linux/ deck/);
# a region variant lives in <platform>-<region> (win-pal, win-jpn). Keeping the
# regions in separate sets is what stops a 50 Hz frame being scored against a
# 60 Hz golden.
if [ "$REGION" = ntsc ]; then GOLDEN_SET="$PLATFORM"; else GOLDEN_SET="$PLATFORM-$REGION"; fi

# D521 (P7): the llvmpipe/WSLg black read-back limitation (N6 / M-48) is a
# property of the GL *driver*, not of the linux platform. Probe the renderer
# and only skip pixcount/framediff when the context is software (llvmpipe/
# softpipe/swrast/dynrecomp). A real driver (Mesa iGPU/dGPU, NVIDIA) reads
# back fine, so the pixel gate runs on linux too. glxinfo missing or
# unrecognised -> stay conservative (skip), i.e. an unknown box behaves
# exactly as before.
LINUX_SOFTWARE_GL=1
GL_PROBE_STATE="no-probe"
if [ "$PLATFORM" = linux ] || [ "$PLATFORM" = deck ]; then
  # Fail-closed: only a CLEAN probe may enable the pixel gate. glxinfo absent,
  # a non-zero exit, no "OpenGL renderer string:" line, an unknown sentinel, or
  # a software renderer all leave LINUX_SOFTWARE_GL=1 (today's skip, same NOTE).
  # GL_PROBE_STATE says WHICH of those it was, so the note never overclaims
  # (D1144 tell T3: the old note asserted "GE_PCDUMP reads black" even on a host
  # whose llvmpipe captures carried fully rendered frames).
  GLX_INFO=$(glxinfo -B 2>/dev/null); GLX_RC=$?
  GLX_RENDERER=$(printf '%s\n' "$GLX_INFO" | sed -n 's/.*OpenGL renderer string:[[:space:]]*//p' | head -n1)
  if [ "$GLX_RC" = 0 ] && [ -n "$GLX_RENDERER" ] && \
     ! printf '%s\n' "$GLX_RENDERER" | grep -qiE '^(unknown|n/?a|none|null)$' && \
     printf '%s\n' "$GLX_RENDERER" | grep -qiE 'llvmpipe|softpipe|swrast|dynrecomp'; then
    GL_PROBE_STATE="software renderer: $GLX_RENDERER"
  elif [ "$GLX_RC" = 0 ] && [ -n "$GLX_RENDERER" ] && \
     ! printf '%s\n' "$GLX_RENDERER" | grep -qiE '^(unknown|n/?a|none|null)$'; then
    LINUX_SOFTWARE_GL=0
    GL_PROBE_STATE="hardware renderer: $GLX_RENDERER"
  fi
fi

# Only ever stop the game process THIS script started (never other instances:
# the maintainer may be playing), and only as a watchdog fallback -- every run
# normally ends through GE_QUITFRAME's orderly quit (D344: a hard kill of a
# live GL/audio process has caused a host BSOD).
GAMEPID=""
kill_ours() { [ -n "$GAMEPID" ] && kill "$GAMEPID" >/dev/null 2>&1; GAMEPID=""; }

# name -> -level_XX  (mission order; matches playtest.sh / level_sweep.sh)
LEVELS=(
  "dam:33" "facility:34" "runway:35" "surface1:36" "bunker1:09" "silo:20"
  "frigate:26" "surface2:43" "bunker2:27" "statue:22" "archives:24"
  "streets:29" "depot:30" "train:25" "jungle:37" "control:23" "caverns:39"
  "cradle:41" "aztec:28" "egypt:32" "cuba:54"
)
norm() { echo "$1" | tr 'A-Z' 'a-z' | tr -d ' _-'; }
resolve_level() {
  local arg="$1"
  if [[ "$arg" =~ ^[0-9]+$ ]]; then echo "num:$(printf '%02d' "$arg")"; return; fi
  local key; key=$(norm "$arg")
  for e in "${LEVELS[@]}"; do
    [ "$(norm "${e%%:*}")" = "$key" ] && { echo "${e%%:*}:${e##*:}"; return; }
  done
  echo ""
}
name_for_num() {
  local num="$1"
  for e in "${LEVELS[@]}"; do [ "${e##*:}" = "$num" ] && { echo "${e%%:*}"; return; }; done
  echo "level_$num"
}

# --- md5 of a binary (portable: md5sum / md5 / shasum fallback) ----------
md5_of() {
  if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | cut -d' ' -f1
  elif command -v md5 >/dev/null 2>&1; then md5 -q "$1"
  elif command -v shasum >/dev/null 2>&1; then shasum "$1" | cut -d' ' -f1
  else echo ""; fi
}

# --- build-if-stale (SKIPPED in prebuilt-binary mode, D1136) -------------
if [ "$NO_BUILD" = 1 ]; then
  # No cmake configure, no `cmake --build`, no build-dir existence requirement:
  # this mode exists for a box with no compiler (Steam Deck Desktop Mode; the
  # artifact was built in an older-glibc WSL, §D94). Everything downstream —
  # the ROMID/region guard, the staged work dir, the pinned ini + canonical
  # eep, the per-level windows, GE_QUITFRAME — is the same golden recipe.
  if [ ! -f "$EXE" ]; then
    echo "error: --no-build: no binary at $EXE (pass --exe PATH for an explicit artifact)" >&2
    exit 2
  fi
  if [ ! -x "$EXE" ]; then
    echo "error: --no-build: $EXE is not executable (fail closed; no build is attempted)" >&2
    exit 2
  fi
  EXE_MD5=$(md5_of "$EXE")
  EXE_NOTE="exe=$EXE md5=${EXE_MD5:-UNKNOWN}"
  echo "prebuilt exe: $EXE md5=${EXE_MD5:-UNKNOWN} (no build attempted: --exe/--no-build mode, D1136)"
else
if [ ! -d "$BUILD_DIR" ]; then
  echo "error: $BUILD_DIR missing — configure it first (./build-pc.sh for win;" >&2
  echo "  cmake -S . -B build-linux -G Ninja -DROMID=ntsc-final for linux)" >&2
  exit 2
fi
# D981 (region-aware since D1129): $EXE is a named region's output and the
# goldens are that region's frames. A build dir last configured for another
# region would rebuild THAT region here and leave $EXE stale, and the gate would
# then pass on an old binary — so the cached ROMID must match the selected region.
cached_romid=$(sed -n 's/^ROMID:STRING=//p' "$BUILD_DIR/CMakeCache.txt" 2>/dev/null)
if [ -n "$cached_romid" ] && [ "$cached_romid" != "$REGION_ROMID" ]; then
  echo "error: $BUILD_DIR is configured for $cached_romid; the gate needs $REGION_ROMID" >&2
  echo "  (run ./build-pc.sh $REGION_ROMID first, or pass the matching --region)" >&2
  exit 2
fi
BUILD_LOG=$(mktemp)
if ! cmake --build "$BUILD_DIR" -j 8 >"$BUILD_LOG" 2>&1; then
  echo "BUILD FAILED"
  cat "$BUILD_LOG" >&2
  rm -f "$BUILD_LOG"
  exit 2
fi
rm -f "$BUILD_LOG"
if [ ! -x "$EXE" ] && [ ! -f "$EXE" ]; then
  echo "error: build produced no $EXE" >&2
  exit 2
fi
fi

# --- golden lookup: tools_pc/golden/<level>/<GOLDEN_SET>/ where GOLDEN_SET is
#     <platform> for ntsc and <platform>-<region> for a region variant ----------
golden_dir_for() {
  local name="$1"
  local per="$ROOT/tools_pc/golden/$name/$GOLDEN_SET"
  if [ -d "$per" ] && ls "$per"/*.png >/dev/null 2>&1; then echo "$per"; return; fi
  echo ""
}

# --- per-run isolation (replaces the old ini/eep pin + restore of <repo>/data):
#     every level runs with CWD = a fresh temp work dir holding its OWN data/
#     (the game resolves data/ from its CWD first, port/src/system.c) and its own
#     ppm/ -- the repo's data/ is only READ, never modified, so concurrent runs
#     (-j N) cannot clobber each other and an interrupted run cannot leave the
#     maintainer's ge007.ini / ge007.eep swapped. Golden frames are captured at
#     640x480 with every other option at its compiled-in default (a personal ini
#     changes the frame), and the frame depends on the save's CONTENT (D529), so
#     each work dir gets the pinned defaults-only ini + the canonical save
#     (tools_pc/golden/ge007.eep, in-tree so a fresh clone or CI can run it).
CANON_EEP="$ROOT/tools_pc/golden/ge007.eep"
[ -f "$CANON_EEP" ] || { echo "error: canonical golden save missing: $CANON_EEP (D529)" >&2; exit 2; }

# D1155 addendum: name the input state a verdict was produced from.
# The pixel gate does NOT read the build dir's ge007.ini - stage_workdir() writes a
# synthesized one into the staged work dir (template below, Video.FpsCap pinned to the
# region sim rate) and copies the canonical golden save. That was worth printing: a
# "which ini did this run under?" question should be answered from the log, not by
# reading the tool, and a build-dir ini carrying [Mod] keys or Game.AllUnlocked is the
# drift this records against (the interactive/tooling runs in build-pc/data/ do carry such keys).
input_state_note() {
  local ini_md5
  ini_md5=$(printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\nFpsCap = %s\n' "$REGION_FPS" |
    { if command -v md5sum >/dev/null 2>&1; then md5sum | cut -d' ' -f1
      elif command -v md5 >/dev/null 2>&1; then md5 -q
      elif command -v shasum >/dev/null 2>&1; then shasum | cut -d' ' -f1
      else echo ""; fi; })
  echo "inputs: staged work dir; gate-synthesized ini md5 ${ini_md5:-unknown} (Window 640x480, DeckPresetApplied=1, FpsCap pinned to $REGION_FPS for $REGION, no [Mod] section); save $(basename "$CANON_EEP") md5 $(md5_of "$CANON_EEP"); seed $GOLDEN_SEED; VERIFY_INI_EXTRA=${VERIFY_INI_EXTRA:+set}${VERIFY_INI_EXTRA:-unset}"
}
input_state_note
ROMID="${GE_ROMID:-$(sed -n 's/^ROMID:[A-Za-z]*=//p' "$BUILD_DIR/CMakeCache.txt" 2>/dev/null | head -n1)}"
ROMID="${ROMID:-ntsc-final}"
# Fail closed (D1129): the ROM + sidecars staged per run must be the gated
# region's. A stripped copy with no CMakeCache and a GE_ROMID that contradicts
# --region stages the wrong cart and every frame mismatch then reads as a
# regression.
if [ "$ROMID" != "$REGION_ROMID" ]; then
  echo "error: --region $REGION needs romid $REGION_ROMID but would stage $ROMID" >&2
  echo "  (check data/ge007.$REGION_ROMID.z64 + pccg-$REGION_ROMID + pcmodels-$REGION_ROMID, or drop GE_ROMID)" >&2
  exit 2
fi
for need in "ge007.$ROMID.z64" "pccg-$ROMID" "pcmodels-$ROMID"; do
  [ -e "$ROOT/data/$need" ] || { echo "error: $ROOT/data/$need missing (needed to build the per-run work dir; set GE_ROMID to pick another region)" >&2; exit 2; }
done
# stage_workdir DIR -> populate DIR/data (the game creates DIR/ppm itself)
stage_workdir() {
  local d="$1"
  mkdir -p "$d/data" &&
  cp "$ROOT/data/ge007.$ROMID.z64" "$d/data/" &&
  cp -r "$ROOT/data/pccg-$ROMID" "$ROOT/data/pcmodels-$ROMID" "$d/data/" &&
  cp "$CANON_EEP" "$d/data/ge007.eep" &&
  # Video.DeckPresetApplied: the D283 Steam Deck preset would otherwise switch
  # a fresh ini to fullscreen 1280x800 on a Deck, and no frame would compare.
  # Video.FpsCap (D966; region-aware per D1129): the goldens are exact-frame
  # stems, so the pin must EQUAL the region's sim rate. With the shipped default
  # (Auto) on a >60 Hz panel, D578 interpolation runs presents at the display
  # rate and the sim state at a given stem drifts run to run -- measured
  # 2026-10-17 on a 120 Hz display: dam 2.74%/4.13% vs 0.01% pinned, frigate
  # 1.26%/1.94% vs 0.09% (pinned runs byte-identical to each other).
  # PAL's sim runs at 50 Hz (REFRESH_PAL), so its pin is 50, not 60: a 60 cap
  # there asks for 60 presents over 50 sim frames, which switches interpolation
  # ON and captures blended frames. Measured on Dam, 3 staged runs per setting
  # (same seed/ini/script): cap 60 spreads 0.04-2.5 % per stem run to run; cap
  # 50 spreads 0.010-0.013 %. A gate pinned below the sim rate would measure
  # display timing instead of rendering.
  printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nDeckPresetApplied = 1\nFpsCap = %s\n' "$REGION_FPS" > "$d/data/ge007.ini" &&
  # VERIFY_INI_EXTRA: extra ini lines for an option-specific gate (D578:
  # '[Video]\nFpsCap = 120\nVSync = 0'); the goldens are captured without it.
  # D1155 addendum: VERIFY_INI_EXTRA is the only path by which a content-mutating key
  # can enter a pixel gate (a loaded [Mod] section swaps textures, Game.AllUnlocked and
  # Game.CutContent change which content exists), so a content key there is refused rather
  # than silently compared against vanilla goldens. Override with VERIFY_ALLOW_CONTENT=1
  # when the gate is deliberately measuring modded content.
  if [ -n "${VERIFY_INI_EXTRA:-}" ] && [ "${VERIFY_ALLOW_CONTENT:-0}" != 1 ] &&
     printf '%b\n' "$VERIFY_INI_EXTRA" | grep -qiE '^\[mod\]|^[[:space:]]*mod[[:space:]]*=|allunlocked|cutcontent|xbla|hdtextures'; then
    echo "error: VERIFY_INI_EXTRA carries a content-mutating key ([Mod] section, Mod=, AllUnlocked, CutContent, Xbla*): a pixel gate run against vanilla goldens with modded content is not a vanilla verdict (D1155). Set VERIFY_ALLOW_CONTENT=1 to do it deliberately." >&2
    exit 2
  fi
  { [ -z "${VERIFY_INI_EXTRA:-}" ] || printf '%b\n' "$VERIFY_INI_EXTRA" >> "$d/data/ge007.ini"; }
}
# EXIT only (D534): INT/TERM just exit, which fires EXIT.
CUR_CAPDIR=""
trap 'kill_ours; kill $(jobs -rp) 2>/dev/null; [ -n "${SWEEP_TMP:-}" ] && rm -rf "$SWEEP_TMP"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# --- run one level -> sets globals: R_STATUS R_FRAMES R_SYM R_BRIEF -------
run_one() {
  local name="$1" num="$2" dump="$3" watchdog="${4:-90}"
  local capdir; capdir=$(mktemp -d)
  CUR_CAPDIR="$capdir"
  stage_workdir "$capdir" ||
    { echo "error: cannot stage the work dir $capdir (data copy failed)" >&2; rm -rf "$capdir"; exit 2; }
  [ "$USER_DUMP" = 1 ] || dump=$(golden_dump_for "$name")
  local script="$SCRIPT"
  [ "$USER_SCRIPT" = 1 ] || script=$(golden_script_for "$name")
  R_STATUS=""; R_FRAMES=0; R_SYM=""; R_BRIEF=""; R_INTERP=""

  # Quit right after the last requested GE_PCDUMP frame via GE_QUITFRAME (an
  # orderly D344 quit), instead of idling out the watchdog; the watchdog stays
  # the safety net for a level that never gets there (hang / flake).
  local lo hi step lastframe quitframe=""
  IFS='-:' read -r lo hi step <<< "$dump"
  if [[ "$lo" =~ ^-?[0-9]+$ && "$hi" =~ ^-?[0-9]+$ ]]; then
    [[ "$step" =~ ^[0-9]+$ && "$step" -gt 0 ]] || step=1
    lastframe=$(( lo + step * ( (hi - lo) / step ) ))
    quitframe=$(( lastframe + 2 ))
  fi

  ( cd "$capdir" && export GE_PCDUMP="$dump"
    [ -n "$quitframe" ] && export GE_QUITFRAME="$quitframe"
    [ -n "$script" ] && export GE_INPUTSCRIPT="$script"
    export GE_RSEED="$GOLDEN_SEED"
    unset GE_DETERM GE_DETERM_TRACE   # D958: goldens assume default wall-clock timing (Dam phase re-base)
    export GE_FAKE_DECK=0   # the D283 Deck preset forces 1280x800 fullscreen over the pinned ini
    exec "$EXE" "-level_$num" ) >"$capdir/run.log" 2>&1 &
  local gamepid=$!
  GAMEPID=$gamepid

  local ticks=0 max_ticks=$(( watchdog * 5 ))   # 0.2s ticks
  while kill -0 "$gamepid" 2>/dev/null && [ "$ticks" -lt "$max_ticks" ]; do
    sleep 0.2
    ticks=$((ticks + 1))
  done
  if kill -0 "$gamepid" 2>/dev/null; then
    echo "  watchdog: $name still running after ${watchdog}s, stopping it" >&2
    kill_ours
  fi
  wait "$gamepid" 2>/dev/null
  GAMEPID=""
  mkdir -p "$capdir/ppm"

  R_FRAMES=$(ls "$capdir/ppm"/*.ppm 2>/dev/null | wc -l)

  # D1129: the port says so out loud when it is presenting faster than the
  # region's sim rate. That means the captured frame is a blended in-between
  # frame, so flag it on the verdict line instead of letting it read as render
  # drift.
  grep -q 'frame interpolation on' "$capdir/run.log" 2>/dev/null && R_INTERP=on

  # D1152: the exact-frame gate is only reproducible in the PACING REGIME the
  # goldens were harvested in. Measured on the Windows gate box: two dam runs
  # 25 s apart at panel 120 Hz gave BYTE-IDENTICAL captures, and the 2026-10-23
  # and 2026-10-24 full sweeps (different days) agreed to the 5-decimal
  # worst_cell on all 21 levels; after the panel dropped to 60 Hz the same exe +
  # level + seed gave three different capture sets (0 px, then 214/117/56 px, then
  # 1003/5791/10843 px over tol) and 10 of 21 sweep rows flipped to REGRESSION.
  # The D600 tick-lock tell fires in BOTH regimes (measured at 120 Hz too), and
  # GE_DETERM does not restore reproduction at 60 Hz, so the panel mode is the
  # only usable tell -- and it is not in the gate's own run.log at FpsCap 60
  # (the port only prints "display mode: refresh N Hz" on the interpolation
  # path), so the harness asks the host for it.
  R_REFRESH=$(display_refresh_hz)
  R_TICKLOCK=armed
  grep -q 'D600: tick lock not converging' "$capdir/run.log" 2>/dev/null && R_TICKLOCK=guard-fired
  grep -q 'D600: tick lock disabled for the session' "$capdir/run.log" 2>/dev/null && R_TICKLOCK=lock-disabled
  R_PACING="${R_REFRESH:-?}Hz/$R_TICKLOCK"
  R_PACE_FAIL=0

  if [ -f "$capdir/ge007.crash.log" ]; then
    R_STATUS=CRASH
    cp "$capdir/ge007.crash.log" "$capdir/crash.log"
    # Step 9 (R5): crash_brief.py owns address extraction + symbolication
    # (both platforms -- the old inline `0x1[0-9a-fA-F]{8,}` grep here
    # assumed the Windows 0x140000000 image base and would never match a
    # Linux no-PIE 0x20000000-based address) and prints a dispatch-ready
    # brief with known-parked-signature and porting-notes/findings hits.
    R_BRIEF=$(python "$ROOT/tools_pc/crash_brief.py" \
      --crash-log "$capdir/crash.log" --exe "$EXE" --platform "${PLATFORM/deck/linux}" \
      --level "$name" --json 2>&1)
    R_SYM=$(echo "$R_BRIEF" | python -c "
import json,sys
s=sys.stdin.read(); i=s.find('{')
try:
    d,_=json.JSONDecoder().raw_decode(s[i:]) if i>=0 else (None,0)
    f=d['frames'][0]
    print('%s %s' % (f.get('func') or '??', f.get('loc') or ''))
except Exception:
    print('')
" 2>/dev/null)
  elif [ "$R_FRAMES" -eq 0 ]; then
    R_STATUS=NO-FRAMES
  else
    R_STATUS=PASS
  fi
  CAPDIR="$capdir"
}

# D1152: the display refresh the host is driving, probed once per gate process
# (the value the pacing-regime note compares against). Probe failure is reported
# as "unknown" and never fails a gate by itself -- only --require-refresh turns
# a regime mismatch into a FAIL. No machine-specific paths; the probe just asks
# the platform's own display tool.
DISPLAY_REFRESH_CACHE=unset
display_refresh_hz() {
  [ "$DISPLAY_REFRESH_CACHE" = unset ] || { printf '%s' "$DISPLAY_REFRESH_CACHE"; return; }
  local v=""
  case "$PLATFORM" in
    win)
      if command -v powershell >/dev/null 2>&1; then
        v=$(powershell -NoProfile -Command \
            'Get-CimInstance Win32_VideoController | ForEach-Object { $_.CurrentRefreshRate }' 2>/dev/null \
            | tr -d '\r' | grep -E '^[0-9]+$' | sort -n | tail -1)
      fi ;;
    *)
      if command -v xrandr >/dev/null 2>&1; then
        v=$(xrandr 2>/dev/null | sed -n 's/.* refresh \([0-9][0-9]*\)\.[0-9].*/\1/p' | sort -n | tail -1)
      fi ;;
  esac
  [ -n "$v" ] || v="unknown"
  DISPLAY_REFRESH_CACHE=$v
  printf '%s' "$v"
}

# --- verdict emission --------------------------------------------------------
emit_verdict() {
  local name="$1" status="$2" frames="$3" worst="$4" sym="$5" note="${6:-}"
  # Prebuilt mode stamps which binary was gated on every verdict line (D1136);
  # unset in normal mode, so a default run prints exactly what it printed before.
  if [ -n "${EXE_NOTE:-}" ]; then note="${note:+$note; }$EXE_NOTE"; fi
  echo "$name: $status  frames=$frames${worst:+ worst_cell=$worst}${sym:+ crash_sym=\"$sym\"}${note:+  ($note)}"
  if [ "$JSON" = 1 ]; then
    python3 - "$name" "$PLATFORM" "$REGION" "$status" "$frames" "$worst" "$sym" "$note" "$NO_BUILD" "$EXE" "$EXE_MD5" <<'EOF'
import json, sys
name, plat, region, status, frames, worst, sym, note, no_build, exe, exe_md5 = sys.argv[1:12]
obj = {"level": name, "platform": plat, "region": region, "status": status, "frames": int(frames)}
if worst: obj["worst_cell"] = float(worst)
if sym:   obj["crash_sym"] = sym
if note:  obj["note"] = note
if no_build == "1":
    obj["exe"] = exe
    obj["exe_md5"] = exe_md5
print(json.dumps(obj))
EOF
  fi
}

verify_level() {
  local name="$1" num="$2" dump="$3" watchdog="${4:-90}"
  run_one "$name" "$num" "$dump" "$watchdog"
  local status="$R_STATUS" frames="$R_FRAMES" sym="$R_SYM" worst="" note=""

  if [ "$status" = PASS ]; then
    if { [ "$PLATFORM" = linux ] || [ "$PLATFORM" = deck ]; } && [ "$LINUX_SOFTWARE_GL" = 1 ]; then
      note="pixcount/framediff skipped, no pixel verdict on this host (${GL_PROBE_STATE}; install mesa-utils for glxinfo or run on hardware GL)"
    else
      local last; last=$(ls "$CAPDIR"/ppm/*.ppm 2>/dev/null | tail -1)
      if [ -n "$last" ] && ! python3 "$ROOT/tools_pc/pixcount.py" "$last" >/dev/null 2>&1; then
        status=NO-FRAMES; note="frames present but all-clear (pixcount 0)"
      else
        local gdir; gdir=$(golden_dir_for "$name")
        if [ -n "$gdir" ]; then
          local fdiff; fdiff=$(python3 "$ROOT/tools_pc/framediff.py" "$CAPDIR/ppm" --golden "$gdir" --json 2>&1)
          local fexit=$?
          # framediff --json sandwiches the JSON blob between human-readable
          # per-frame lines and a summary line -- pull it out by scanning
          # from the first '{' with a raw JSON decoder instead of assuming
          # the whole stream parses.
          worst=$(echo "$fdiff" | python3 -c "
import json,sys
s = sys.stdin.read()
i = s.find('{')
try:
    d, _ = json.JSONDecoder().raw_decode(s[i:]) if i >= 0 else (None, 0)
    print(max((r.get('worst_cell',0) for r in d['results']), default=0))
except Exception:
    print('')
" 2>/dev/null)
          # exit 1 = a real per-frame threshold fail (pixel/cell/hash delta).
          # exit 2 = a structural mismatch (missing/size) -- most commonly the
          # golden's frame stems don't line up with this run's --dump window
          # (goldens are captured at GOLDEN_DUMP; a
          # sweep using a different stride has nothing to compare against
          # rather than a real regression). exit 3 = a frame was captured at a
          # different size than its golden (e.g. the Deck dumping 1280x800
          # against 640x480 goldens): nothing was compared, so it is a fail,
          # never a pass. Exits 1 and 3 are verdict fails.
          case "$fexit" in
            1) status=REGRESSION; note="framediff vs $gdir" ;;
            3) status=REGRESSION; note="frame size differs from golden $gdir (not compared)" ;;
            2) note="golden frame stems don't match --dump window ($dump) for $gdir" ;;
          esac
          local tolpct; tolpct=$(golden_tolpct_for "$name")
          if [ "$fexit" = 0 ] && [ -n "$tolpct" ]; then
            local xout; xout=$(python3 "$ROOT/tools_pc/framediff.py" "$CAPDIR/ppm" --golden "$gdir" --exact --tol 2 --tol-pct "$tolpct" 2>&1)
            if [ $? -eq 1 ]; then
              status=REGRESSION
              note="per-pixel: $(echo "$xout" | grep -m1 FAIL | sed 's/^FAIL //') (limit ${tolpct}%)"
            fi
          fi
        else
          note="no golden for $name/$GOLDEN_SET yet (capture with capture_p7.sh -p $GOLDEN_SET -e <exe>)"
        fi
      fi
    fi
  fi

  local brief="$R_BRIEF"
  if [ "$status" = NO-FRAMES ] && [ -f "$CAPDIR/run.log" ]; then
    # stderr, not stdout: sweep mode captures verify_level's stdout via
    # `out=$(...)` and only keeps its first line (`head -1`) as the verdict
    # summary -- anything printed here on stdout would become that first
    # line and clip the real verdict (and, worse, the --json line further
    # down). stderr bypasses the capture and reaches the terminal/log file
    # directly.
    echo "  -- $name run.log tail (NO-FRAMES, no crash -- likely startup/init failure) --" >&2
    tail -n 30 "$CAPDIR/run.log" | sed 's/^/  | /' >&2
  fi
  [ "${R_INTERP:-}" = on ] && note="${note:+$note; }interp capture: presents above the $REGION_FPS Hz sim (blended frames; check the FpsCap pin)"
  # D1152: name the pacing regime on the verdict whenever it is not the regime
  # this platform's goldens were measured to be reproducible in. The Windows
  # golden regime is 120 Hz (D1152); no regime is recorded for linux/deck, so
  # those platforms print nothing extra unless --require-refresh is passed.
  if [ -n "${REQUIRE_REFRESH:-}" ]; then
    if [ "$R_REFRESH" != "$REQUIRE_REFRESH" ]; then
      note="${note:+$note; }pacing=$R_PACING but the gate requires $REQUIRE_REFRESH Hz: run-to-run reproduction is NOT expected in this regime (D1152)"
      R_PACE_FAIL=1
    fi
  elif [ "$PLATFORM" = win ] && [ "$R_REFRESH" != "unknown" ] && [ "$R_REFRESH" != "$WIN_GOLDEN_REFRESH" ]; then
    note="${note:+$note; }pacing=$R_PACING, goldens are reproducible on this platform at $WIN_GOLDEN_REFRESH Hz (D1152): re-check this row with the panel back in that mode"
  fi
  if [ -n "${KEEP_CAPS:-}" ]; then   # D1139: keep the frames + the run log for post-hoc questions
    mkdir -p "$KEEP_CAPS/$name" &&
      { cp "$CAPDIR"/ppm/*.ppm "$CAPDIR/run.log" "$KEEP_CAPS/$name/" 2>/dev/null ||
        echo "warning: --keep-caps: could not copy the $name captures into $KEEP_CAPS/$name" >&2; }
  fi
  rm -rf "$CAPDIR"
  emit_verdict "$name" "$status" "$frames" "$worst" "$sym" "$note"
  if [ "$status" = CRASH ] && [ -n "$brief" ]; then
    # crash_brief.py's --json output sandwiches the JSON blob after the
    # human-readable brief -- print only the brief part here.
    echo "$brief" | awk '/^\{/{exit} {print}'
  fi
  case "$status" in PASS) [ "${R_PACE_FAIL:-0}" = 1 ] && return 1; return 0 ;; *) return 1 ;; esac
}

# --- dispatch ----------------------------------------------------------------
case "$MODE" in
  single)
    resolved=$(resolve_level "$LEVEL_ARG")
    [ -z "$resolved" ] && { echo "unknown level '$LEVEL_ARG'" >&2; exit 2; }
    name="${resolved%%:*}"; num="${resolved##*:}"
    [ "${resolved%%:*}" = num ] && name=$(name_for_num "$num")
    verify_level "$name" "$num" "${DUMP:-$GOLDEN_DUMP}"
    ;;

  sweep)
    RESULTS_JSON=()
    RC=0
    subset="${SWEEP_LEVELS:-${SWEEP_SUBSET:-}}"
    entries=("${LEVELS[@]}")
    if [ -n "$subset" ]; then
      # D1151: sweep entries are name:num pairs, and the loop below trusts the
      # number it is given. A bare name left num == name, so the game ran some
      # other level while the verdict compared THAT level's goldens -- measured
      # 2026-10-24 as a uniform worst_cell ~150 on ten levels at once, which
      # reads exactly like ten regressions. Every entry is now resolved to its
      # canonical name:num pair, a mismatched pair is an error, and a bare name
      # is expanded (with a note on stderr) instead of being run wrong.
      read -ra raw <<< "$subset"
      entries=()
      for e in "${raw[@]}"; do
        [ -n "$e" ] || continue
        n="${e%%:*}"
        pair=$(resolve_level "$n")
        [ -n "$pair" ] || { echo "error: unknown level '$n' in the sweep subset (D1151)" >&2; exit 2; }
        case $pair in num:*) pair="$(name_for_num "${pair##*:}"):${pair##*:}" ;; esac
        if [ "$e" != "$n" ]; then
          num="${e##*:}"
          if [ "$num" != "${pair##*:}" ]; then
            echo "error: sweep subset entry '$e' names ${pair%%:*} but asks for -level_$num; canonical is $pair" >&2
            echo "  a name/number mismatch compares one scene's captures against another level's goldens (the uniform worst_cell ~150 signature, D1151)" >&2
            exit 2
          fi
        else
          echo "note: sweep subset entry '$n' expanded to $pair (entries are name:num; D1151)" >&2
        fi
        entries+=("$pair")
      done
      [ "${#entries[@]}" -gt 0 ] || { echo "error: sweep subset '$subset' resolved to no levels (D1151)" >&2; exit 2; }
    fi
    # -j N: up to N levels at once, each in its own work dir (see above).
    echo "pacing: display refresh=$(display_refresh_hz) Hz tick-lock recorded per level; the Windows goldens are reproducible at $WIN_GOLDEN_REFRESH Hz (D1152)"
    # Per-level stdout/stderr/rc are buffered in $SWEEP_TMP and replayed in the
    # ORIGINAL level order, so the output is identical to a sequential sweep.
    SWEEP_TMP=$(mktemp -d)
    wd=60; [ "$JOBS" -gt 1 ] && wd=90   # slower under contention; still only a fallback
    nxt=0
    flush_done() {   # emit every finished level that is next in order
      local blocking="${1:-0}" rc nm j
      while [ "$nxt" -lt "${#entries[@]}" ]; do
        if [ ! -f "$SWEEP_TMP/$nxt.rc" ]; then
          [ "$blocking" = 1 ] && { sleep 0.2; continue; }
          return
        fi
        rc=$(cat "$SWEEP_TMP/$nxt.rc")
        [ -s "$SWEEP_TMP/$nxt.err" ] && cat "$SWEEP_TMP/$nxt.err" >&2
        [ "$rc" -ne 0 ] && RC=1
        if [ -s "$SWEEP_TMP/$nxt.out" ]; then
          # Pre-existing bug (found alongside D244's diagnostics): `head -1`
          # silently discarded emit_verdict's --json line on every sweep run;
          # keep the verdict line (head -1) and pull the JSON line separately.
          head -1 "$SWEEP_TMP/$nxt.out"
          if [ "$JSON" = 1 ]; then
            j=$(grep -m1 '^{' "$SWEEP_TMP/$nxt.out")
            [ -n "$j" ] && RESULTS_JSON+=("$j")
          fi
        else
          nm="${entries[$nxt]%%:*}"
          echo "$nm: NO-FRAMES  frames=0  (setup failed -- see stderr)"
          RC=1
        fi
        nxt=$((nxt + 1))
      done
    }
    idx=0
    for e in "${entries[@]}"; do
      n="${e%%:*}"; num="${e##*:}"
      while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do sleep 0.2; flush_done; done
      (
        trap 'kill_ours; [ -n "$CUR_CAPDIR" ] && rm -rf "$CUR_CAPDIR"; exit 143' TERM
        RCV=2   # an `exit` inside run_one (setup failure) still writes an rc
        trap 'echo "$RCV" > "$SWEEP_TMP/$idx.rc"' EXIT
        verify_level "$n" "$num" "${DUMP:-$GOLDEN_DUMP}" "$wd" >"$SWEEP_TMP/$idx.out" 2>"$SWEEP_TMP/$idx.err"
        RCV=$?
      ) &
      idx=$((idx + 1))
      flush_done
    done
    flush_done 1
    wait
    echo "SWEEP DONE"
    if [ "$JSON" = 1 ] && [ "${#RESULTS_JSON[@]}" -gt 0 ]; then
      { printf '['
        for i in "${!RESULTS_JSON[@]}"; do
          [ "$i" -gt 0 ] && printf ','
          printf '%s' "${RESULTS_JSON[$i]}"
        done
        printf ']\n'
      }
    fi
    exit $RC
    ;;

  parity)
    [ -z "$LEVEL_ARG" ] && { echo "usage: verify.sh parity <level> --against DIR" >&2; exit 2; }
    [ -z "$AGAINST" ] && { echo "parity needs --against DIR (the other platform's capture)" >&2; exit 2; }
    resolved=$(resolve_level "$LEVEL_ARG")
    [ -z "$resolved" ] && { echo "unknown level '$LEVEL_ARG'" >&2; exit 2; }
    name="${resolved%%:*}"; num="${resolved##*:}"
    run_one "$name" "$num" "${DUMP:-$GOLDEN_DUMP}" 90
    if [ "$R_STATUS" != PASS ]; then
      emit_verdict "$name" "$R_STATUS" "$R_FRAMES" "" "$R_SYM"
      rm -rf "$CAPDIR"; exit 1
    fi
    python3 "$ROOT/tools_pc/framediff.py" "$CAPDIR/ppm" --golden "$AGAINST" --tol 2 --tol-pct 0.5 --exact ${JSON:+--json}
    rc=$?
    rm -rf "$CAPDIR"
    exit $rc
    ;;
esac
