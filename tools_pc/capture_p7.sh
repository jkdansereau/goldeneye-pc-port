#!/bin/bash
# P7 golden capture on Linux (mirrors tools_pc/verify.sh's golden recipe).
#
# Usage: capture_p7.sh [-b BUILD_DIR] [-p PLATFORM] [-j N] <level_name>:<num> [...]
#   BUILD_DIR  build dir holding ge007.x86_64, relative to the repo root
#              (default: build-linux). The repo root is the parent of the
#              directory this script lives in, so the script can be invoked
#              from anywhere; no machine-specific path is baked in.
#   -e EXE     explicit exe path (repo-relative), for a build dir whose binary
#              is NOT named ge007.x86_64 — e.g. the region artifacts of the RC
#              build matrix: -b build-pc-pal -e build-pc-pal/ge007.pal.x86_64.exe
#              -p win-pal (D1129). The romid still comes from the BUILD_DIR cache,
#              so the staged cart always matches the exe being captured.
#   env CAP_PYTHON  python to write the PNGs with (default: probe python3/python).
#              Needed when the PATH that carries the game's runtime DLLs also
#              shadows a python build that has Pillow (on Windows the exe needs
#              /mingw64/bin FIRST on PATH, and that mingw python has no Pillow).
#   env GE_ROMID   romid override (default: from <BUILD_DIR>/CMakeCache.txt).
#   PLATFORM   golden set to write: tools_pc/golden/<level>/<PLATFORM>/
#              (default: linux; `deck` = Steam Deck set, same exe/recipe;
#              region variants use <platform>-<region>, e.g. `win-pal`).
#   -j N       run up to N levels concurrently (default 1); result lines
#              print in the original level order. Each game quits via
#              GE_QUITFRAME (the only kill is `timeout`'s own-child watchdog).
#              PIXEL RESULTS ASSUME EACH INSTANCE HOLDS 60 fps (D117: the
#              intro flyby is wall-clock paced): use -j 2-3 only on a strong
#              GPU with nothing else loading it (no local LLM loaded); use
#              -j 1 on weak boxes (Steam Deck, Intel HD 3000, ...).
#   Isolation: every level runs with CWD = a fresh temp work dir holding its
#   OWN data/ (copy of ge007.<romid>.z64 + pccg-<romid>/ + pcmodels-<romid>/ +
#   the canonical save tools_pc/golden/ge007.eep + the pinned 640x480 ini) and
#   its own ppm/ (the game resolves data/ from its CWD first). The repo's
#   data/ is only READ, never modified; the work dir is removed after each
#   level. ROMID comes from <BUILD_DIR>/CMakeCache.txt, else the single
#   data/ge007.*.z64 present, else ntsc-final (override: GE_ROMID).
#   Writes only: <repo>/tools_pc/golden/<level>/<PLATFORM>/ and the per-level
#   run logs <repo>/cap_<level>.log (scratch, never tracked).
#   Windows: run from Git Bash/MSYS2 with -b build-pc -p win (no DISPLAY needed;
#   the .exe resolves from <BUILD_DIR>/ge007.x86_64).
#   Runs on a stripped copy of the repo on the device (Steam Deck Desktop
#   Mode: DISPLAY=:0 bash, python3 + PIL, no compiler): put the prebuilt binary
#   at <BUILD_DIR>/ge007.x86_64 and data/ + tools_pc/{verify.sh,golden/ge007.eep}
#   in the copy.
#   DISPLAY must be inherited from the caller -- the capture needs a real GL
#   context, and there is deliberately no default display/XAUTHORITY here.
#
# Deck-preset / Game-Mode capture mode (D1136): `-p deck-gamemode` (or the
#   `--deck-preset` switch, which sets that same golden-set name).
#   What it captures: the D283 Steam Deck PRESET configuration without Deck
#   hardware -- GE_FAKE_DECK=1 (port/src/video.c:videoDetectSteamDeck) plus an
#   ini pinned the way the preset leaves it: [Window] 1280x800 +
#   [Video] Fullscreen = 1, DeckPresetApplied = 1 (so nothing re-applies the
#   preset mid-run), FpsCap = the region's sim rate. Everything else is the
#   golden recipe unchanged (canonical eep, pinned seed, per-level windows/
#   scripts from verify.sh, GE_QUITFRAME). The frame-cap pin stays = the sim
#   rate on purpose: the SHIPPED Deck config (VSync 1 / FpsCap -1 Auto on a
#   90 Hz panel -> interpolation) is a different, blended gate question and is
#   NOT what this mode captures (see docs/ROADMAP.md "Pixel gate vs the Auto
#   frame-cap default" and tools_pc/golden/README.md).
#   Where it writes: scratch/capture-p7/deck-gamemode/<level>/ by DEFAULT
#   (.ppm + .png; scratch/ is gitignored). It writes into
#   tools_pc/golden/<level>/deck-gamemode/ ONLY with an explicit
#   `--write-baseline` AND only if that directory is currently EMPTY; a
#   non-empty set is refused with a reason (creating or replacing a baseline is
#   a maintainer decision, not a routine capture -- §D90). The refusal runs
#   BEFORE anything is launched.
#
# GE_FAKE_DECK=0 on every run: on a Steam Deck the D283 preset would force
# 1280x800 fullscreen over the pinned 640x480 ini (harmless elsewhere).
# The deck-gamemode mode is the deliberate exception: GE_FAKE_DECK=1 + a
# 1280x800 fullscreen ini (see the mode block above).
#
# Recipe: the per-level windows/scripts/seed are READ OUT OF tools_pc/verify.sh
# (golden_dump_for / golden_script_for / GOLDEN_SEED) so this tool and the gate
# cannot drift apart -- see tools_pc/golden/README.md for what the windows are
# and why (D522). GE_QUITFRAME = last requested frame + 2 (orderly quit, D344).
#
# D523 (SUPERSEDED by D529): the win/ set was captured with a save file, and
# the frame depends on the save's CONTENT (D529's A/B: facility 177.47 on the
# 2026-10-05 playtest save, 0.0-0.25 on the four other candidates). This tool
# installs the CANONICAL save (tools_pc/golden/ge007.eep, in-tree; verify.sh
# does the same for the gate) rather than trusting a local eep -- a local
# playtest save is exactly this class of drift. (History: the P7 round of
# 2026-10-04 ran with a cleared eep; that set was re-captured 2026-10-05, D525.)
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR=build-linux; PLATFORM=linux; JOBS=1; EXE_ARG=""
DECK_GAMEMODE=0; WRITE_BASELINE=0
usage() {
  echo "usage: capture_p7.sh [-b BUILD_DIR] [-p PLATFORM] [-j N] [-e EXE] [--deck-preset] [--write-baseline] <level_name>:<num> ..."
  echo "  --deck-preset        capture the D283 Deck-preset config (sets -p deck-gamemode,"
  echo "                         GE_FAKE_DECK=1, 1280x800 fullscreen); output goes to"
  echo "                         scratch/capture-p7/deck-gamemode/<level>/ unless --write-baseline"
  echo "  --write-baseline      deck-gamemode only: write tools_pc/golden/<level>/deck-gamemode/,"
  echo "                         and ONLY if that set is currently empty (a baseline is a"
  echo "                         maintainer decision; a non-empty set is refused, D1136)"
}
# Options may appear before or after the level specs (getopts permutation kept).
LEVEL_ARGS=()
while [ $# -gt 0 ]; do
  case "$1" in
    -b|-p|-j|-e)
      [ $# -ge 2 ] || { echo "error: $1 needs an argument"; exit 2; }
      case "$1" in
        -b) BUILD_DIR="$2" ;; -p) PLATFORM="$2" ;; -j) JOBS="$2" ;; -e) EXE_ARG="$2" ;;
      esac
      shift 2 ;;
    --deck-preset)   DECK_GAMEMODE=1; PLATFORM=deck-gamemode; shift ;;
    --write-baseline) WRITE_BASELINE=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) LEVEL_ARGS+=("$1"); shift ;;
  esac
done
if [ "${#LEVEL_ARGS[@]}" -gt 0 ]; then set -- "${LEVEL_ARGS[@]}"; else set --; fi
case "$JOBS" in ''|*[!0-9]*|0) echo "error: -j needs a positive integer (got '$JOBS')"; exit 2 ;; esac
case "$PLATFORM" in ''|*[!A-Za-z0-9_-]*) echo "error: bad PLATFORM '$PLATFORM'"; exit 2 ;; esac
case "$PLATFORM" in deck-gamemode) DECK_GAMEMODE=1 ;; esac
if [ "$DECK_GAMEMODE" = 0 ] && [ "$WRITE_BASELINE" = 1 ]; then
  echo "error: --write-baseline is only meaningful for the deck-gamemode set"; exit 2
fi
# Baseline hygiene (D1136): a deck-gamemode capture lands in scratch/ unless the
# operator explicitly asks for a baseline, and even then only where no baseline
# exists yet. Checked for EVERY requested level BEFORE anything is launched.
baseline_guard() {   # LEVEL -> exit 0 writable (no output); exit 1 + reason on stdout
  local d="$ROOT/tools_pc/golden/$1/$PLATFORM" n
  [ -d "$d" ] || return 0
  n=$(ls "$d"/*.png 2>/dev/null | grep -c .)
  [ "${n:-0}" = 0 ] && return 0
  echo "tools_pc/golden/$1/$PLATFORM already holds $n baseline frame(s)"
  return 1
}
if [ "$DECK_GAMEMODE" = 1 ] && [ "$WRITE_BASELINE" = 1 ]; then
  for spec in "$@"; do
    reason=$(baseline_guard "${spec%%:*}") || { echo "error: refusing --write-baseline: $reason";
      echo "  (creating or replacing a golden baseline is a maintainer decision, not a routine";
      echo "   capture run -- §D90; delete the set deliberately first, or drop --write-baseline";
      echo "   and capture to scratch/capture-p7/deck-gamemode/ instead)"; exit 2; }
  done
fi
[ "$#" -gt 0 ] || { echo "error: no <level_name>:<num> specs given"; exit 2; }
if [ -n "$EXE_ARG" ]; then EXE="$ROOT/$EXE_ARG"; else EXE="$ROOT/$BUILD_DIR/ge007.x86_64"; fi
[ -x "$EXE" ] || { echo "error: no executable at $EXE (pass -b BUILD_DIR, or -e EXE for a region artifact)"; exit 2; }
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) ;;   # Windows (Git Bash / MSYS2): the desktop is the GL context; no DISPLAY
  *) [ -n "${DISPLAY:-}" ] || { echo "error: DISPLAY is unset; the capture needs a real GL context (no default provided)"; exit 2; } ;;
esac
PY="${CAP_PYTHON:-}"
if [ -n "$PY" ]; then
  "$PY" -c "import PIL" >/dev/null 2>&1 || { echo "error: CAP_PYTHON='$PY' has no Pillow (PIL)"; exit 2; }
else
  for c in python3 python; do "$c" -c "import PIL" >/dev/null 2>&1 && { PY=$c; break; }; done
fi
[ -n "$PY" ] || { echo "error: no python with Pillow (PIL) on PATH (needed to write the PNGs; set CAP_PYTHON)"; exit 2; }
VSH="$ROOT/tools_pc/verify.sh"
[ -f "$VSH" ] || { echo "error: no tools_pc/verify.sh under $ROOT (the recipe lives there)"; exit 2; }
CANON_EEP="$ROOT/tools_pc/golden/ge007.eep"
[ -f "$CANON_EEP" ] || { echo "error: canonical golden save missing: $CANON_EEP (D529)"; exit 2; }
cd "$ROOT"   # golden paths are root-relative (tools_pc/golden/)

ROMID="${GE_ROMID:-$(sed -n 's/^ROMID:[A-Za-z]*=//p' "$ROOT/$BUILD_DIR/CMakeCache.txt" 2>/dev/null | head -n1)}"
if [ -z "$ROMID" ]; then
  roms=$(ls "$ROOT"/data/ge007.*.z64 2>/dev/null)
  if [ "$(printf '%s\n' "$roms" | grep -c .)" = 1 ]; then
    ROMID=$(basename "$roms" .z64); ROMID="${ROMID#ge007.}"
  else ROMID=ntsc-final; fi
fi
for need in "ge007.$ROMID.z64" "pccg-$ROMID" "pcmodels-$ROMID"; do
  [ -e "$ROOT/data/$need" ] || { echo "error: $ROOT/data/$need missing (needed for the per-run work dir; set GE_ROMID to pick another region)"; exit 2; }
done
# The frame-cap pin must EQUAL the region's sim rate or the capture is of blended
# presents rather than exact frames (D1129; same rule as verify.sh's REGION_FPS).
case "$ROMID" in
  pal-final) REGION_FPS=50 ;;
  *)         REGION_FPS=60 ;;
esac

# recipe comes from the tracked gate tool, not from this file
eval "$(grep -m1 '^GOLDEN_DUMP=' "$VSH")"
eval "$(grep -m1 '^golden_dump_for()'  "$VSH")"
eval "$(grep -m1 '^golden_script_for()' "$VSH")"
eval "$(grep -m1 '^GOLDEN_SEED=' "$VSH")"

TMPROOT=$(mktemp -d)
SCRATCH="$ROOT/scratch/capture-p7/deck-gamemode"   # deck-gamemode output dir (scratch/, gitignored)
FAKE_DECK=0; [ "$DECK_GAMEMODE" = 1 ] && FAKE_DECK=1
trap 'kill $(jobs -rp) 2>/dev/null; rm -rf "$TMPROOT"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# capture_one NAME NUM -> prints the result line on stdout
capture_one() {
  local name="$1" num="$2" dump script lo hi step last qf w t0 t1 rc n f stem
  dump=$(golden_dump_for "$name")
  script=$(golden_script_for "$name")
  IFS='-:' read -r lo hi step <<< "$dump"
  last=$(( lo + step * ((hi - lo) / step) ))
  qf=$(( last + 2 ))
  w="$TMPROOT/$name"; rm -rf "$w"; mkdir -p "$w/data"
  # D531/D529: every level gets the CANONICAL save (the frame depends on its
  # content) and the pinned defaults-only ini -- in its OWN data/. Normal modes
  # pin 640x480 exactly as verify.sh's gate ini does; the deck-gamemode mode pins
  # the ini the way the D283 Deck preset LEAVES it (borderless fullscreen
  # 1280x800 = the Deck panel, DeckPresetApplied = 1 so the preset does not
  # re-apply mid-run) and pairs it with GE_FAKE_DECK=1 (D1136).
  cp "$ROOT/data/ge007.$ROMID.z64" "$w/data/" &&
  cp -r "$ROOT/data/pccg-$ROMID" "$ROOT/data/pcmodels-$ROMID" "$w/data/" &&
  cp "$CANON_EEP" "$w/data/ge007.eep" &&
  # FpsCap = the region's sim rate (D966, region-aware per D1129): matches
  # verify.sh's pinned gate ini, so a re-capture produces the same frame stems
  # the goldens have (60 on ntsc/jpn, 50 on pal — a cap above the sim rate turns
  # interpolation on and captures blended frames).
  if [ "$DECK_GAMEMODE" = 1 ]; then
    printf '[Window]\nWidth = 1280\nHeight = 800\n[Video]\nFullscreen = 1\nDeckPresetApplied = 1\nFpsCap = %s\n' "$REGION_FPS" > "$w/data/ge007.ini" ||
      { echo "== $name rc=setup-failed frames=0 secs=0 window=$dump"; return; }
  else
    printf '[Window]\nWidth = 640\nHeight = 480\n[Video]\nFpsCap = %s\n' "$REGION_FPS" > "$w/data/ge007.ini" ||
      { echo "== $name rc=setup-failed frames=0 secs=0 window=$dump"; return; }
  fi
  t0=$(date +%s)
  ( cd "$w" && export GE_PCDUMP="$dump" GE_QUITFRAME="$qf" GE_INPUTSCRIPT="$script" \
      GE_RSEED="$GOLDEN_SEED" GE_FAKE_DECK="$FAKE_DECK"; timeout 300 "$EXE" -level_"$num" ) > "$ROOT/cap_$name.log" 2>&1
  rc=$?
  n=0
  # Where the frames go (D1136): deck-gamemode captures to scratch/ by default
  # -- a fresh dir per level (§D95 tell 2: a reused capture dir is an
  # accumulator that reports last week's frames) -- and only into the golden
  # tree with the guarded --write-baseline. Normal modes are unchanged.
  local dst
  if [ "$DECK_GAMEMODE" = 1 ] && [ "$WRITE_BASELINE" = 1 ]; then
    reason=$(baseline_guard "$name") ||
      { echo "== $name rc=refused frames=0 secs=0 window=$dump reason=$reason"; rm -rf "$w"; return; }
    dst="$ROOT/tools_pc/golden/$name/$PLATFORM"
  elif [ "$DECK_GAMEMODE" = 1 ]; then
    dst="$SCRATCH/$name"
  else
    dst="$ROOT/tools_pc/golden/$name/$PLATFORM"
  fi
  if [ "$DECK_GAMEMODE" = 1 ]; then rm -rf "$dst"; mkdir -p "$dst/ppm"; fi
  if [ -d "$w/ppm" ]; then
    mkdir -p "$dst"
    for f in "$w"/ppm/*.ppm; do
      [ -f "$f" ] || continue
      stem=$(basename "$f" .ppm)
      "$PY" -c "import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])" \
        "$f" "$dst/$stem.png"
      [ "$DECK_GAMEMODE" = 1 ] && cp "$f" "$dst/ppm/"
      n=$((n+1))
    done
  fi
  rm -rf "$w"
  t1=$(date +%s)
  # Self-check (D1129): if the port turned interpolation on, this capture is a
  # blended frame and will not be reproducible — say so on the result line.
  interp=""
  grep -q 'frame interpolation on' "$ROOT/cap_$name.log" 2>/dev/null && interp=" WARN: capture is on the blended path (check the FpsCap pin)"
  if [ "$DECK_GAMEMODE" = 1 ]; then
    echo "== $name rc=$rc frames=$n secs=$((t1-t0)) window=$dump fpscap=$REGION_FPS romid=$ROMID fake_deck=$FAKE_DECK out=$dst$interp"
  else
    echo "== $name rc=$rc frames=$n secs=$((t1-t0)) window=$dump fpscap=$REGION_FPS romid=$ROMID$interp"
  fi
}

# validate every spec up front, then run up to JOBS at once; results are
# replayed in the original order
i=0
for spec in "$@"; do
  name="${spec%%:*}"; num="${spec##*:}"
  [ "$name" != "$num" ] || { echo "error: bad spec $spec"; exit 2; }
done
nxt=0
flush_done() {
  local blocking="${1:-0}"
  while [ "$nxt" -lt "$i" ] || { [ "$blocking" = 1 ] && [ "$nxt" -lt "$total" ]; }; do
    if [ ! -f "$TMPROOT/res.$nxt" ]; then
      [ "$blocking" = 1 ] && { sleep 0.2; continue; }
      return
    fi
    cat "$TMPROOT/res.$nxt"; nxt=$((nxt + 1))
  done
}
total=$#
for spec in "$@"; do
  name="${spec%%:*}"; num="${spec##*:}"
  while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do sleep 0.2; flush_done; done
  ( capture_one "$name" "$num" > "$TMPROOT/res.$i.tmp"; mv "$TMPROOT/res.$i.tmp" "$TMPROOT/res.$i" ) &
  i=$((i + 1))
  flush_done
done
flush_done 1
wait
