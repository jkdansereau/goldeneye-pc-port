#!/usr/bin/env bash
#
# Package a Windows GoldenEye 007 PC port build for distribution.
#
# Run from anywhere, inside the MSYS2 MINGW64 shell, AFTER ./build-pc.sh:
#
#     tools_pc/bundle-win.sh [VERSION]
#
# Produces, under dist/ :
#     goldeneye-pc-port-<VERSION>-win64/        the unpacked bundle
#     goldeneye-pc-port-<VERSION>-win64.zip     + .zip.sha256
#
# The bundle contains ONLY: the engine executable, its MinGW / SDL2 / zlib
# runtime DLLs, a README, and license texts. It contains NO ROM and NO game
# assets (textures, audio, models, levels, text) — the user supplies those at
# runtime from a ROM they own. The script hard-fails if a ROM image or an
# oversized blob ends up inside the bundle.
#
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"

# D1158: the fallback version comes from `git describe`, and describe is hijackable by any
# tag — the `backup/…` and `archive/…` tags this repo keeps for superseded release tips turned
# the download name into a *path* (dist/goldeneye-pc-port-backup/release-v0.7.0-issued-…-win64/)
# and shipped a mis-named package. Restrict describe to release tags, flatten any separator, and
# refuse a nested name outright. For a release cut, pass the version explicitly
# (tools_pc/bundle-win.sh 0.7.0-<sha>) — that is how every published name was produced.
if [ -n "${1:-}" ]; then
  VERSION="$1"
else
  VERSION="$(git describe --tags --match 'v[0-9]*' --always --dirty 2>/dev/null | tr '/' '-')"
  [ -n "$VERSION" ] || VERSION="0.0.0-dev"
fi
VERSION="${VERSION#v}"                                  # strip a leading "v"
NAME="goldeneye-pc-port-${VERSION}-win64"
case "$NAME" in
  */*) echo "error: refusing a nested bundle name ($NAME) — pass the version explicitly" >&2; exit 1 ;;
esac
OUT="dist/${NAME}"
MINGW="${MINGW_PREFIX:-/mingw64}"

# Prefer the real build output; a local build-pc/ can also hold renamed A/B or
# probe copies (ge007.abpad.exe, ...) that sort first (CI's fresh tree has one).
EXE=""
for cand in build-pc/ge007.x86_64.exe build-pc/ge007*.exe; do
  if [ -f "$cand" ]; then EXE="$cand"; break; fi
done
[ -n "$EXE" ] || { echo "error: no build-pc/ge007*.exe found — run ./build-pc.sh first" >&2; exit 1; }

echo "==> Bundling $EXE  ->  $NAME"
rm -rf "$OUT"
mkdir -p "$OUT/licenses"
cp "$EXE" "$OUT/"

# --- sibling-region executables -----------------------------------------
# port/src/romdata.c relaunches the exe matching the ROM the user actually has
# (region re-exec guard), so shipping all three region builds makes a single
# bundle work for US/PAL/JP ROMs. CI builds all three into build-pc/; a local
# bundle only has the region it built, and the rest are skipped with a message.
SIBLING_EXES=()
# D1179: the RC matrix builds each region in its own dir (BUILD_DIR=build-pc-pal
# ./build-pc.sh pal-final, D1177) while this lookup was single-dir, so a matrix-run
# bundle would silently ship the region it built and drop the other two — which is
# the region re-exec path (port/src/romdata.c) failing for a PAL or JP ROM user.
# CI's single-dir layout still works; a missing sibling is still reported.
#
# D1240: listing candidates in order was not a safe tie-break. build-pc/ keeps the
# pal/jpn exes of whatever region was last built *there*, so after a ntsc-only
# rebuild of a new tip the stale siblings won and the bundle shipped an older build
# with no word about it (2026-11-27: a bundle named for a47ce708 carried the
# previous tip's pal/jpn exes; only the identity tier on the test box caught it).
# Selection is now by the stamp each exe reports: a sibling must stamp the same
# build as the primary engine, the newest match wins, and a region whose only
# candidates stamp a different build fails the bundle instead of shipping a
# mismatched artifact. A region with no candidate at all is still a skip.
exe_stamp() {   # what an exe says it was built from (--version; the identity tier's read)
  [ -f "$1" ] || return 0
  "$1" --version 2>&1 | sed -n 's/^[[:space:]]*build[[:space:]]*:[[:space:]]*//p' | head -1
}
file_age() { find "$1" -printf '%T@\n' 2>/dev/null | cut -d. -f1; }
PRIMARY_STAMP=$(exe_stamp "$EXE")
STAMP_MATCHES=1
case "${PRIMARY_STAMP:-unknown}" in unknown|"unknown (unknown)"|"") STAMP_MATCHES=0 ;; esac
echo "    primary engine stamp: ${PRIMARY_STAMP:-<none reported>}$([ "$STAMP_MATCHES" = 0 ] && echo ' — sibling selection falls back to mtime')"

SIBLING_EXES=()
SIB_BAD=0
for reg in pal jpn; do
  cands=("build-pc/ge007.$reg.x86_64.exe" "build-pc-$reg/ge007.$reg.x86_64.exe")
  have=0; for c in "${cands[@]}"; do [ -f "$c" ] && have=1; done
  if [ "$have" = 0 ]; then
    echo "    . ge007.$reg.x86_64.exe not built — skipped (run ./build-pc.sh $reg-final to include it)"
    continue
  fi
  best=""; best_stamp=""; best_age=-1
  for c in "${cands[@]}"; do
    [ -f "$c" ] || continue
    st=$(exe_stamp "$c")
    if [ "$STAMP_MATCHES" = 1 ] && [ "$st" != "$PRIMARY_STAMP" ]; then continue; fi
    age=$(file_age "$c"); [ -n "$age" ] || age=0
    if [ -z "$best" ] || [ "$age" -gt "$best_age" ]; then best="$c"; best_stamp="$st"; best_age="$age"; fi
  done
  if [ -n "$best" ]; then
    cp "$best" "$OUT/"
    SIBLING_EXES+=("$best")
    echo "    + $(basename "$best") (region re-exec, from $(dirname "$best"), stamp ${best_stamp:-<none>})"
  else
    SIB_BAD=$((SIB_BAD+1))
    echo "    X ge007.$reg.x86_64.exe: every candidate stamps a DIFFERENT build than the primary (${PRIMARY_STAMP})" >&2
    for c in "${cands[@]}"; do
      [ -f "$c" ] && echo "        $c stamps $(exe_stamp "$c" || echo '<none>')" >&2
    done
    echo "      cure: ./build-pc.sh $reg-final (in build-pc or BUILD_DIR=build-pc-$reg), or delete the stale copy" >&2
  fi
done
if [ "$SIB_BAD" -gt 0 ]; then
  echo "error: $SIB_BAD region sibling(s) could not be bundled at the primary build — a bundle must not mix builds (D1240)" >&2
  exit 1
fi

# --- runtime DLLs ---------------------------------------------------------
# Explicit allowlist; the import-closure check below fails the bundle if the exe
# imports a DLL that is neither on this list nor a Windows system DLL.
# Search order: the MinGW prefix first (authoritative), then the build directory
# — a hand-staged runtime DLL next to the engine (SDL2.dll on boxes whose MinGW
# has the import library but not the binary) is a legitimate source, but it must
# be *found*, never silently skipped.
DLLS=(
  SDL2.dll
  zlib1.dll
  libz-1.dll   # newer MSYS2 zlib names its DLL libz-1.dll; whichever exists ships
  libwinpthread-1.dll
  libstdc++-6.dll
  libgcc_s_seh-1.dll
  libssp-0.dll
)
EXEDIR="$(dirname "$EXE")"
for d in "${DLLS[@]}"; do
  src=""
  for cand in "$MINGW/bin/$d" "$EXEDIR/$d"; do
    if [ -f "$cand" ]; then src="$cand"; break; fi
  done
  if [ -n "$src" ]; then
    cp "$src" "$OUT/"
    echo "    + $d  (from $src)"
  else
    echo "    . $d (not in $MINGW/bin or $EXEDIR — skipped)"
    # D1179: $MINGW is ${MINGW_PREFIX:-/mingw64}. Run this script from the MSYS2
    # MINGW64 shell, where /mingw64 is the real prefix; from a non-MSYS2 bash
    # (Git for Windows) the same name resolves to Git's own mingw64, which has no
    # SDL2.dll, and the bundle falls to the build dir. The import-closure guard
    # below catches it loudly (D1147) — the cure is to re-run with
    # MINGW_PREFIX pointing at the MSYS2 prefix.
  fi
done

# sdl2-compat (MSYS2's SDL2 package since late 2026) loads SDL3.dll at run time,
# which no import table shows: without it the game blocks at startup.
if grep -aq sdl2-compat "$OUT/SDL2.dll" 2>/dev/null && [ ! -f "$OUT/SDL3.dll" ]; then
  echo "error: SDL2.dll is sdl2-compat but SDL3.dll is not bundled (pin the real SDL2 package; see ci.yml)" >&2
  exit 1
fi

# --- verify the import closure ------------------------------------------
# Ground truth is the engine's PE import table, not ldd's path resolution: an
# ldd-only check flags just MinGW-prefix-resolved DLLs and stays silent about a
# DLL the exe needs that resolved next to the build output (D1147: that is how a
# win64 bundle passed its own guard while shipping no SDL2.dll at all).
missing=0
SYSDLL='^(kernel32|ntdll|user32|gdi32|ole32|oleaut32|advapi32|shell32|shlwapi|comdlg32|imm32|version|winmm|winusb|setupapi|iphlpapi|ws2_32|dbghelp|powrprof|psapi|wtsapi32|crypt32|cfgmgr32|bcrypt|secur32|userenv|uxtheme|hid|synchronization|dwrite|runtimeobject|msvcrt|msvcr[0-9]*|msvcp[0-9]*|vcruntime[0-9]*|api-ms-win[A-Za-z0-9-]*)\.dll$'
PY=""
for cand in python3 python; do
  if command -v "$cand" >/dev/null 2>&1; then PY="$cand"; break; fi
done
BUNDLE_EXES=("$OUT/$(basename "$EXE")")
for sib in ${SIBLING_EXES[@]+"${SIBLING_EXES[@]}"}; do
  BUNDLE_EXES+=("$OUT/$(basename "$sib")")
done
if [ -n "$PY" ] && [ -f tools_pc/pe_imports.py ]; then
  # Windows-native python prints CRLF; strip CR before any comparison.
    imports="$("$PY" tools_pc/pe_imports.py "${BUNDLE_EXES[@]}" 2>/dev/null | tr -d '\015')"
  if [ -n "$imports" ]; then
    nimp=0
    while read -r name; do
      [ -n "$name" ] || continue
      nimp=$((nimp + 1))
      if printf '%s\n' "$name" | grep -qiE "$SYSDLL"; then continue; fi
      if [ ! -f "$OUT/$name" ]; then
        echo "    MISSING: $name (imported by the engine; not bundled, not a system DLL)" >&2
        missing=1
      fi
    done <<< "$imports"
    echo "    import closure: $(printf '%s\n' "$imports" | sort -u | wc -l) imported DLLs checked against the bundle"
  else
    echo "    (pe_imports.py produced nothing — falling back to ldd)" >&2
  fi
fi
if [ "$missing" -eq 0 ] && command -v ldd >/dev/null 2>&1; then
  # Secondary check: every MinGW-resolved dependency must be bundled too.
  for ex in "$EXE" ${SIBLING_EXES[@]+"${SIBLING_EXES[@]}"}; do
    while read -r name _ path _; do
      case "$path" in
        "$MINGW"/*|*/mingw64/*)
          [ -f "$OUT/$name" ] || { echo "    MISSING: $name  ($path)" >&2; missing=1; } ;;
      esac
    done < <(ldd "$ex")
  done
elif [ -z "$PY" ]; then
  echo "error: neither python nor ldd is available to verify the dependency closure" >&2
  exit 1
fi
[ "$missing" -eq 0 ] || { echo "error: the engine imports DLLs that are not in the bundle (see above)" >&2; exit 1; }

# --- docs + licenses ---------------------------------------------------
EXE_NAME="$(basename "$EXE")"
sed -e "s|@VERSION@|${VERSION}|g" \
    -e "s|@PLATFORM@|Windows x86-64|g" \
    -e "s|@EXE@|${EXE_NAME}|g" \
    -e "s|@DEPS@||g" \
    -e "s|@DECK@||g" \
    -e "s|@LICENSE_EXTRA@| (SDL2, zlib and the MinGW-w64 runtime)|g" \
    tools_pc/dist/README.md.in > "$OUT/README.md"
cp NOTICE  "$OUT/licenses/NOTICE"
cp LICENSE "$OUT/licenses/LICENSE-port-MIT.txt"
[ -f port/fast3d/LICENSE.txt ] && cp port/fast3d/LICENSE.txt "$OUT/licenses/LICENSE-fast3d.txt"
# L2 (v0.7.0 legal review): the Dab-derived port code (XBLA HD draw passes,
# ROM patch decoder, archive import) travels with its upstream MIT text.
[ -f port/src/LICENSE.dab.txt ] && cp port/src/LICENSE.dab.txt "$OUT/licenses/LICENSE-dab-MIT.txt"
# D957 R18: the MSYS2 package names are libwinpthread / winpthreads and
# mingw-w64-libraries / mingw-w64-crt (the bare `mingw-w64` never existed).
for l in SDL2 zlib gcc-libs libwinpthread winpthreads mingw-w64 mingw-w64-libraries mingw-w64-crt; do
  [ -d "$MINGW/share/licenses/$l" ] && cp -r "$MINGW/share/licenses/$l" "$OUT/licenses/$l"
done
# Some MSYS2 installs (CI's) have no share/licenses dir for gcc-libs or SDL2;
# the bundled libstdc++/libgcc_s (GPL-3.0 + GCC Runtime Library Exception) and
# SDL2 (zlib) still carry their texts, from the tree.
if [ ! -d "$OUT/licenses/gcc-libs" ]; then
  mkdir -p "$OUT/licenses/gcc-libs"
  cp tools_pc/dist/GPL-3.0.txt "$OUT/licenses/gcc-libs/COPYING3"
  cp tools_pc/dist/GCC-RUNTIME-EXCEPTION.txt "$OUT/licenses/gcc-libs/COPYING.RUNTIME"
fi
if [ ! -d "$OUT/licenses/SDL2" ]; then
  mkdir -p "$OUT/licenses/SDL2"
  cp tools_pc/dist/SDL2-LICENSE.txt "$OUT/licenses/SDL2/LICENSE.txt"
fi
if [ ! -d "$OUT/licenses/zlib" ]; then   # D957 R18: in-tree fallback, as for SDL2
  mkdir -p "$OUT/licenses/zlib"
  cp tools_pc/dist/ZLIB-LICENSE.txt "$OUT/licenses/zlib/LICENSE.txt"
fi
# D957 R18: libwinpthread and the mingw-w64 runtime have no in-tree fallback.
# Say so loudly rather than ship a download that silently lacks their texts.
if [ ! -d "$OUT/licenses/libwinpthread" ] && [ ! -d "$OUT/licenses/winpthreads" ]; then
  echo "WARNING: no license text for the bundled libwinpthread (checked $MINGW/share/licenses/{libwinpthread,winpthreads}); check the package before release" >&2
fi
if ! ls -d "$OUT"/licenses/mingw-w64* >/dev/null 2>&1; then
  # D1158: this line used to read like a lookup failure in this script. It is not one:
  # this MSYS2 install exposes share/licenses/{gcc-libs,libwinpthread} and ships no
  # mingw-w64 CRT text at all (no such package directory exists here). The CRT objects
  # linked into the exe are declared in NOTICE; their license/disclaimer text has to be
  # vendored in-tree (tools_pc/dist/, next to GPL-3.0.txt) before a download is published.
  echo "WARNING: no mingw-w64 CRT license text on this box ($MINGW/share/licenses provides gcc-libs + libwinpthread only). The CRT is declared in NOTICE; vendor its text in tools_pc/dist/ before publishing (D1158)." >&2
fi

# --- save converter (D492): emulator .eep <-> port .eep, stdlib-only -----
mkdir -p "$OUT/tools"
cp tools_pc/eep_convert.py "$OUT/tools/"

# --- asset-prep tool -------------------------------------------------
# The port needs two ROM-derived directories (data/pcmodels-<region>/ and
# data/pccg-<region>/) that we cannot ship. prepare-assets.py regenerates
# them from the user's own ROM using only the Python standard library. It is
# assembled fresh from the tree here so it can never drift from the emit
# scripts. The vendored inputs are decomp layout/symbol metadata (.inc.c /
# .csv), NOT game assets (no textures, audio, models, levels, or text).
PREP="$OUT/prepare-assets"
mkdir -p "$PREP/vendor/scripts" "$PREP/vendor/assets/obseg"
cp tools_pc/dist/prepare-assets/prepare-assets.py "$PREP/"
cp tools_pc/d43_emit.py tools_pc/d69_emit.py       "$PREP/"
cp tools_pc/d88_emit.py tools_pc/d88_propdefs.py   "$PREP/"   # d88 = per-level stage setup (+ its only local import)
cp scripts/filelist.u.csv scripts/filelist.e.csv scripts/filelist.j.csv "$PREP/vendor/scripts/"
cp assets/obseg/file_resource_table.inc.c          "$PREP/vendor/assets/obseg/"
# d43_emit.py os.walk()s assets/ for every *modelFileHeader.inc.c — preserve paths.
( cd . && find assets -iname 'modelfileheader.inc.c' -print0 \
    | xargs -0 -I{} cp --parents {} "$PREP/vendor/" )
nmh="$(find "$PREP/vendor/assets" -iname 'modelfileheader.inc.c' | wc -l)"
echo "    + prepare-assets/ (emit scripts + $nmh model headers)"
[ "$nmh" -gt 400 ] || { echo "error: prepare-assets vendored only $nmh model headers — expected ~512" >&2; exit 1; }

# Mod import at boot (mod-loader M2): the converter imports a dropped-in mod
# or full mod ROM through modprepare + its helpers, run with CWD=vendor/.
# Their repo-relative reads ride along under vendor/: gen_romassets.py
# (the filelist CSVs it parses live in vendor/scripts/) and the vanilla band
# constants port/src/romassets_<r>.s (read by modtextures for the texture
# band, via modprepare's --tree vendor).
cp tools_pc/modprepare.py tools_pc/modtable.py tools_pc/modtextures.py \
    tools_pc/modprops.py "$PREP/"
cp scripts/gen_romassets.py "$PREP/vendor/scripts/"
mkdir -p "$PREP/vendor/port/src"
cp port/src/romassets_u.s port/src/romassets_e.s port/src/romassets_j.s \
    "$PREP/vendor/port/src/"
echo "    + prepare-assets/ (mod importer: modprepare + helpers + vendor port/src)"

# Frozen first-run converter (drop-in ROM support): the engine spawns this
# when data/pcmodels-* / data/pccg-* are missing (port/src/romconvert.c).
# CI builds it with PyInstaller before bundling; a local bundle needs the
# same step:  python -m PyInstaller --onefile --name ge007-convert \
#                --distpath tools_pc/dist/prepare-assets \
#                tools_pc/dist/prepare-assets/prepare-assets.py
CV="$REPO_ROOT/tools_pc/dist/prepare-assets/ge007-convert.exe"
[ -f "$CV" ] || { echo "error: $CV not found — freeze it with PyInstaller first (see above)" >&2; exit 1; }
cp "$CV" "$PREP/"
echo "    + prepare-assets/ge007-convert.exe ($(du -h "$CV" | cut -f1))"
# D1236 gate: every module the loose .py files import must be inside the onefile.
"$PREP/ge007-convert.exe" --check-imports || { echo "error: the frozen converter is missing modules its scripts import (D1236) - add them to the freeze anchor in prepare-assets.py" >&2; exit 1; }
# N1 (v0.7.0 legal review, maintainer-approved 2026-10-25): that onefile carries
# PyInstaller's bootloader (GPL-2.0-or-later with the Bootloader Exception) and an
# embedded CPython (PSF license), so their texts travel with the download rather
# than living only in NOTICE's prose.
for lt in PyInstaller-COPYING.txt CPython-LICENSE.txt; do
  if [ -f "tools_pc/dist/$lt" ]; then
    cp "tools_pc/dist/$lt" "$OUT/licenses/$lt"
    echo "    + licenses/$lt"
  else
    echo "WARNING: tools_pc/dist/$lt missing — the bundle ships PyInstaller's bootloader and an embedded CPython without their license texts" >&2
  fi
done

# --- guard: no ROM / game data snuck in --------------------------------
if find "$OUT" -type f \( -iname '*.z64' -o -iname '*.n64' -o -iname '*.v64' \) | grep -q .; then
  echo "error: bundle contains a ROM image — aborting" >&2
  exit 1
fi
# 120 MB: engine + DLLs are a few MB; the frozen ge007-convert (PyInstaller
# --onefile CPython) adds ~15 MB. Anything far beyond that is game data.
BYTES="$(du -sb "$OUT" | cut -f1)"
LIMIT=$((120 * 1024 * 1024))
if [ "$BYTES" -gt "$LIMIT" ]; then
  echo "error: bundle is $BYTES bytes (> 120 MB) — likely contains game data, aborting" >&2
  exit 1
fi

# --- zip + checksum --------------------------------------------------
# Prefer InfoZIP `zip`; fall back to 7-Zip or PowerShell Compress-Archive so a
# stock MSYS2 MINGW64 shell (which ships neither `zip` nor `unzip`) still works.
zip_dir() {  # $1 = archive name, $2 = dir to add (both relative to dist/)
  if command -v zip >/dev/null 2>&1; then
    ( cd dist && zip -qr "$1" "$2" )
  elif command -v 7z >/dev/null 2>&1; then
    ( cd dist && 7z a -tzip -bso0 -bsp0 "$1" "$2" >/dev/null )
  elif [ -x "/c/Program Files/7-Zip/7z.exe" ]; then
    ( cd dist && "/c/Program Files/7-Zip/7z.exe" a -tzip -bso0 -bsp0 "$1" "$2" >/dev/null )
  elif command -v powershell >/dev/null 2>&1; then
    ( cd dist && powershell -NoProfile -Command \
        "Compress-Archive -Force -Path '$2' -DestinationPath '$1'" )
  else
    echo "error: need one of: zip, 7z, or powershell to package the bundle" >&2
    exit 1
  fi
}
( cd dist && rm -f "${NAME}.zip" "${NAME}.zip.sha256" )
zip_dir "${NAME}.zip" "$NAME"
( cd dist && sha256sum "${NAME}.zip" > "${NAME}.zip.sha256" )

echo "==> dist/${NAME}.zip  ($(du -h "dist/${NAME}.zip" | cut -f1))"
cat "dist/${NAME}.zip.sha256"
( cd dist && unzip -l "${NAME}.zip" ) 2>/dev/null \
  || find "$OUT" -type f | sed "s#^dist/##" | sort
