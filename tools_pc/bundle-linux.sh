#!/usr/bin/env bash
#
# Package a Linux GoldenEye 007 PC port build for distribution.
#
# Run from anywhere, AFTER building (./build-pc.sh or a cmake --build):
#
#     tools_pc/bundle-linux.sh [VERSION]
#
# Produces, under dist/ :
#     goldeneye-pc-port-<VERSION>-linux-x86_64/        the unpacked bundle
#     goldeneye-pc-port-<VERSION>-linux-x86_64.tar.gz  + .tar.gz.sha256
#
# The bundle contains ONLY: the engine executable, its SDL2 library, a README,
# license texts, the prepare-assets/ tool and tools/eep_convert.py. It contains NO ROM and NO game
# assets. SDL2 is bundled (copied next to the exe, whose rpath is set to
# $ORIGIN) so the tarball runs as-is on any distro — including a sideloaded
# Steam Deck — with nothing installed; zlib and libGL are expected from the
# system (preinstalled everywhere that matters, incl. SteamOS). The script
# hard-fails if patchelf is missing or if a ROM image / oversized blob ends up
# inside the bundle.
#
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"

VERSION="${1:-$(git describe --tags --always --dirty 2>/dev/null || echo 0.0.0-dev)}"
VERSION="${VERSION#v}"                                  # strip a leading "v"
NAME="goldeneye-pc-port-${VERSION}-linux-x86_64"
OUT="dist/${NAME}"

# Accept a build from either the CI Linux tree or a local build-pc/ tree.
EXE=""
for cand in build-linux/ge007.x86_64 build-pc/ge007.x86_64 build-linux/ge007* build-pc/ge007*; do
  if [ -f "$cand" ] && [ -x "$cand" ] && [[ "$cand" != *.exe ]]; then EXE="$cand"; break; fi
done
[ -n "$EXE" ] || { echo "error: no Linux ge007 binary found in build-linux/ or build-pc/ — build first" >&2; exit 1; }

echo "==> Bundling $EXE  ->  $NAME"
rm -rf "$OUT"
mkdir -p "$OUT/licenses"
cp "$EXE" "$OUT/"
chmod +x "$OUT/$(basename "$EXE")"
EXE_NAME="$(basename "$EXE")"

# --- bundle SDL2 (turnkey on any distro / Steam Deck) ------------------
# SDL2 is the engine's only non-universal runtime dep. Copy the exact file
# this exe was linked against next to it and point the rpath at $ORIGIN so
# the bundled copy wins over whatever the target system has.
command -v patchelf >/dev/null 2>&1 || {
  echo "error: patchelf is required to bundle SDL2 (apt install patchelf / pacman -S patchelf)" >&2; exit 1; }
SDL2_LIB="$(ldd "$EXE" | awk '/libSDL2/ {print $3; exit}')"
[ -n "$SDL2_LIB" ] && [ -f "$SDL2_LIB" ] || {
  echo "error: cannot locate libSDL2 for $EXE (unexpected ldd output)" >&2; exit 1; }
cp -L "$SDL2_LIB" "$OUT/"
chmod 644 "$OUT/$(basename "$SDL2_LIB")"
patchelf --set-rpath '$ORIGIN' "$OUT/$EXE_NAME"
# ldd reports absolute paths, so match both the relative $OUT and its
# absolute form ($(pwd) == $REPO_ROOT after the cd above).
RESOLVED="$(ldd "$OUT/$EXE_NAME" | awk '/libSDL2/ {print $3; exit}')"
case "$RESOLVED" in
  "$OUT"/*|"$REPO_ROOT/$OUT"/*) echo "    + $(basename "$SDL2_LIB") (bundled; rpath \$ORIGIN)" ;;
  *) echo "error: bundled libSDL2 is not picked up via \$ORIGIN (ldd -> ${RESOLVED:-nothing})" >&2; exit 1 ;;
esac

# --- sibling-region executables ------------------------------------------
# port/src/romdata.c relaunches the exe matching the ROM the user actually has
# (region re-exec guard), so a bundle carrying all three region builds works
# for US/PAL/JP ROMs. CI builds pal-final/jpn-final into build-linux-pal/ and
# build-linux-jpn/ (see .github/workflows/ci.yml); a local build-pc/ tree is
# also accepted. Each gets the same $ORIGIN rpath so the bundled libSDL2 is
# found.
for cand in build-linux-pal/ge007.pal.x86_64 build-pc/ge007.pal.x86_64 \
            build-linux-jpn/ge007.jpn.x86_64 build-pc/ge007.jpn.x86_64; do
  sibname="$(basename "$cand")"
  if [ -f "$cand" ] && [ -x "$cand" ] && [[ "$cand" != *.exe ]] && [ ! -f "$OUT/$sibname" ]; then
    cp "$cand" "$OUT/"
    chmod +x "$OUT/$sibname"
    patchelf --set-rpath '$ORIGIN' "$OUT/$sibname"
    sibres="$(ldd "$OUT/$sibname" | awk '/libSDL2/ {print $3; exit}')"
    case "$sibres" in
      "$OUT"/*|"$REPO_ROOT/$OUT"/*) echo "    + $sibname (region re-exec; bundled libSDL2)" ;;
      *) echo "    WARNING: $sibname does not pick up the bundled libSDL2 via \$ORIGIN (ldd -> ${sibres:-nothing})" >&2 ;;
    esac
  else
    echo "    . $sibname not built — skipped (build pal-final / jpn-final to include it)"
  fi
done

# --- report the remaining dynamic-library needs (system-provided) ------
if command -v ldd >/dev/null 2>&1; then
  echo "    remaining system dependencies (zlib / libGL / libc — preinstalled on desktop distros and SteamOS):"
  ldd "$OUT/$EXE_NAME" | grep -v "/${NAME}/" | sed 's/^/      /' || true
fi

# --- docs + licenses --------------------------------------------------
DEPS_BLOCK=$'## Linux and Steam Deck\n\nSDL2 is bundled in this folder and found automatically (the executable\npoints at its own directory first). zlib and OpenGL come from your system —\npreinstalled on every desktop distro and on SteamOS / Steam Deck.\n\n**Steam Deck:** copy this folder over (USB or a file manager) or download it\non the Deck, do steps 2 and 3 below, then add `@EXE@` to Games → *Add Game*\nas a non-Steam game. The first launch applies Deck-friendly display settings\n(native 1280×800 fullscreen).\n'
# The sed pass below runs before the awk block insert, so expand @EXE@ here.
DEPS_BLOCK="${DEPS_BLOCK//@EXE@/$EXE_NAME}"
# @DECK@: the in-game settings (F10 overlay) controller-mapping guide — only
# meaningful where Steam input mapping exists (Deck / Linux); Windows bundles
# substitute it with nothing.
DECK_BLOCK=$'## Steam Deck: in-game settings (options overlay)\n\nThe options overlay is fully gamepad-driven: it opens with **Select**, the\nD-pad or left stick moves between options (up/down) and changes the selected\nvalue (left/right), **A** opens a page or steps the selected option, **B** goes\nback one page (and closes from the top), and **Start** (or Select again)\ncloses. With a keyboard attached the same overlay is `F10` + arrows/Enter.\n\n'
sed -e "s|@VERSION@|${VERSION}|g" \
    -e "s|@PLATFORM@|Linux x86-64|g" \
    -e "s|@EXE@|${EXE_NAME}|g" \
    -e "s|@LICENSE_EXTRA@| (SDL2; zlib and OpenGL come from your system)|g" \
    tools_pc/dist/README.md.in > "$OUT/README.md.tmp"
# @DEPS@ / @DECK@ are multi-line blocks — substitute them via awk, not sed.
awk -v deps="$DEPS_BLOCK" -v deck="$DECK_BLOCK" \
     '{ if ($0 == "@DEPS@") print deps; else if ($0 == "@DECK@") print deck; else print }' \
    "$OUT/README.md.tmp" > "$OUT/README.md"
rm -f "$OUT/README.md.tmp"

cp NOTICE  "$OUT/licenses/NOTICE"
cp LICENSE "$OUT/licenses/LICENSE-port-MIT.txt"
[ -f port/fast3d/LICENSE.txt ] && cp port/fast3d/LICENSE.txt "$OUT/licenses/LICENSE-fast3d.txt"
# L2/L5 (v0.7.0 legal review): the Dab-derived port code (XBLA HD draw passes,
# ROM patch decoder, archive import) travels with its upstream MIT text in
# EVERY artifact -- NOTICE states it ships in each download's licenses/ folder,
# and only the Windows bundle was honouring that (D1139).
[ -f port/src/LICENSE.dab.txt ] && cp port/src/LICENSE.dab.txt "$OUT/licenses/LICENSE-dab-MIT.txt"
# SDL2 ships under the zlib license; carry the distro's copyright file when
# it exists (Debian/Ubuntu), skip silently elsewhere.
SDL2_LIC="$(dpkg -L libsdl2-2.0-0 2>/dev/null | grep -m1 '/copyright$' || true)"
[ -n "$SDL2_LIC" ] && [ -f "$SDL2_LIC" ] && cp "$SDL2_LIC" "$OUT/licenses/SDL2.txt"
# No dpkg (CI's build image): ship the zlib text from the tree.
if [ ! -f "$OUT/licenses/SDL2.txt" ]; then cp tools_pc/dist/SDL2-LICENSE.txt "$OUT/licenses/SDL2.txt"; fi

# --- save converter (D492): emulator .eep <-> port .eep, stdlib-only -----
mkdir -p "$OUT/tools"
cp tools_pc/eep_convert.py "$OUT/tools/"

# --- asset-prep tool (identical assembly to bundle-win.sh) -----------
PREP="$OUT/prepare-assets"
mkdir -p "$PREP/vendor/scripts" "$PREP/vendor/assets/obseg"
cp tools_pc/dist/prepare-assets/prepare-assets.py "$PREP/"
cp tools_pc/d43_emit.py tools_pc/d69_emit.py       "$PREP/"
cp tools_pc/d88_emit.py tools_pc/d88_propdefs.py   "$PREP/"
cp scripts/filelist.u.csv scripts/filelist.e.csv scripts/filelist.j.csv "$PREP/vendor/scripts/"
cp assets/obseg/file_resource_table.inc.c          "$PREP/vendor/assets/obseg/"
find assets -iname 'modelfileheader.inc.c' -print0 \
  | xargs -0 -I{} cp --parents {} "$PREP/vendor/"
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
# same step:  python3 -m PyInstaller --onefile --name ge007-convert \
#                --distpath tools_pc/dist/prepare-assets \
#                tools_pc/dist/prepare-assets/prepare-assets.py
CV="$REPO_ROOT/tools_pc/dist/prepare-assets/ge007-convert"
[ -f "$CV" ] || { echo "error: $CV not found — freeze it with PyInstaller first (see above)" >&2; exit 1; }
cp "$CV" "$PREP/"
chmod 755 "$PREP/ge007-convert"
echo "    + prepare-assets/ge007-convert ($(du -h "$CV" | cut -f1))"
# D1236 gate: every module the loose .py files import must be inside the onefile.
"$PREP/ge007-convert" --check-imports || { echo "error: the frozen converter is missing modules its scripts import (D1236) - add them to the freeze anchor in prepare-assets.py" >&2; exit 1; }
# Same as bundle-win.sh (N1, v0.7.0 legal review): that onefile carries
# PyInstaller's bootloader (GPL-2.0-or-later with the Bootloader Exception) and
# an embedded CPython (PSF license), and NOTICE says both texts travel in each
# download's licenses/ folder -- which the Linux and macOS bundles were not
# doing (v0.7.0 pre-cut review, D1229).
for lt in PyInstaller-COPYING.txt CPython-LICENSE.txt; do
  if [ -f "tools_pc/dist/$lt" ]; then
    cp "tools_pc/dist/$lt" "$OUT/licenses/$lt"
    echo "    + licenses/$lt"
  else
    echo "WARNING: tools_pc/dist/$lt missing — the bundle ships PyInstaller's bootloader and an embedded CPython without their license texts" >&2
  fi
done

# --- guard: no ROM / game data snuck in ------------------------------
if find "$OUT" -type f \( -iname '*.z64' -o -iname '*.n64' -o -iname '*.v64' \) | grep -q .; then
  echo "error: bundle contains a ROM image — aborting" >&2
  exit 1
fi
# 120 MB: engine + SDL2 are a few MB; the frozen ge007-convert (PyInstaller
# --onefile CPython) adds ~15 MB. Anything far beyond that is game data.
BYTES="$(du -sb "$OUT" | cut -f1)"
LIMIT=$((120 * 1024 * 1024))
if [ "$BYTES" -gt "$LIMIT" ]; then
  echo "error: bundle is $BYTES bytes (> 120 MB) — likely contains game data, aborting" >&2
  exit 1
fi

# --- tarball + checksum ---------------------------------------------
( cd dist && rm -f "${NAME}.tar.gz" "${NAME}.tar.gz.sha256" \
          && tar -czf "${NAME}.tar.gz" "$NAME" \
          && sha256sum "${NAME}.tar.gz" > "${NAME}.tar.gz.sha256" )

echo "==> dist/${NAME}.tar.gz  ($(du -h "dist/${NAME}.tar.gz" | cut -f1))"
cat "dist/${NAME}.tar.gz.sha256"
find "$OUT" -type f | sed "s#^dist/##" | sort
