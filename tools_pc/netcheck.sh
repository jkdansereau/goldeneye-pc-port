#!/bin/bash
# tools_pc/netcheck.sh — three-region syntax sweep of the co-op netplay layer.
#
# Why this exists as a tracked tool: the net layer is absent from a default
# (GE_ONLINE=OFF) compile_commands.json, so replaying build flags proves nothing
# about these files, and CI configures ntsc only. A port/src/net change that
# compiles under NTSC can still be silently broken under PAL/JPN (the §D23
# class: a field that only exists in one region's struct arm). This sweeps all
# 13 sources under all three REGION_DEFS sets.
#
# Tell to know (§D110): the MSYS gcc must have /c/msys64/mingw64/bin on PATH or
# it exits 1 printing NOTHING. "FAIL with empty stderr" is the harness, not the
# code. This script sets PATH itself and prints the stderr on failure.
#
# Usage: bash tools_pc/netcheck.sh [net|file...]   (default: every port/src/net/*.c)
# Exit: 0 = all PASS, 1 = at least one FAIL.
set -u
cd "$(dirname "$0")/.."
export PATH="/c/msys64/mingw64/bin:$PATH"

GCC=${GCC:-gcc}
command -v "$GCC" >/dev/null || { echo "HARNESS ERROR: no gcc on PATH (need the MSYS2 MINGW64 shell)"; exit 2; }

SDL_CFLAGS=$(pkg-config --cflags sdl2 2>/dev/null)
[ -n "$SDL_CFLAGS" ] || { echo "HARNESS ERROR: pkg-config cannot find SDL2"; exit 2; }

# The generated headers a configured build dir provides (hostsched.h, realzlib.h...).
GENINC=build-pc/port/include
[ -d "$GENINC" ] || { echo "HARNESS ERROR: $GENINC missing (configure build-pc first)"; exit 2; }

COMMON="-DAVOID_UB=1 -DPAL=0 -DPLATFORM_64BIT=1 -DPORT=1 -DPORT_ADDR_BASE=0x0 -D_LANGUAGE_C=1"
INC="-Iport/shim -I. -Iinclude -Iinclude/PR -Isrc -Isrc/game -Isrc/libultra -Isrc/libultra/audio"
INC="$INC -Isrc/libultra/gu -Iport/include -I$GENINC"
STD="-pipe -O2 -g -DNDEBUG -std=gnu11 -fno-strict-aliasing -funsigned-char -fwrapv"
WARN="-Wall -Wno-address -Wno-misleading-indentation -Wno-missing-braces -Wno-multichar"
WARN="$WARN -Wno-tautological-compare -Wno-unused-but-set-variable -Wno-unused-value"
WARN="$WARN -Wno-unused-variable -Wno-error=int-conversion -Wno-error=incompatible-pointer-types"
WARN="$WARN -Wno-error=implicit-function-declaration -Wno-pointer-sign"
# The net layer is compiled only under GE_ONLINE, and it includes the vendored
# ENet (<enet/enet.h>, whose sources live under include/).
NET="-DGE_ONLINE -Iport/external/enet/include"

# REGION_DEFS sets, exactly as CMakeLists.txt declares them (finding A1), plus
# GE007_ROMID — the region string the per-region generated versioninfo.h defines
# (build-pc/port/include/versioninfo.h:11), which netplay.c/netprobe.c use for the
# ROM-identity handshake.
regions=(
  "ntsc-final:-DVERSION_US -DLANG_US -DREFRESH_NTSC -DLEFTOVERDEBUG -DLEFTOVERSPECTRUM -DBUGFIX_R0 -DBYTEMATCH"
  "pal-final:-DVERSION_EU -DLANG_EU -DREFRESH_PAL -DBUGFIX_R1 -DBUGFIX_R2 -DBYTEMATCH"
  "jpn-final:-DVERSION_JP -DLANG_JP -DREFRESH_NTSC -DBUGFIX_R1 -DLEFTOVERDEBUG -DLEFTOVERSPECTRUM -DBYTEMATCH"
)

# Keywords: "net" = every port/src/net/*.c (the GE_ONLINE layer). Anything else is
# taken as a file path, so a change set can be swept exactly.
if [ "$#" -eq 1 ] && [ "$1" = net ]; then
    mapfile -t files < <(git ls-files 'port/src/net/*.c')
elif [ "$#" -gt 0 ]; then
    files=("$@")
else
    mapfile -t files < <(git ls-files 'port/src/net/*.c')
fi
[ "${#files[@]}" -gt 0 ] || { echo "HARNESS ERROR: no files to sweep"; exit 2; }

pass=0; fails=0; errf=$(mktemp)
for f in "${files[@]}"; do
    for r in "${regions[@]}"; do
        name=${r%%:*}; defs=${r#*:}
        # shellcheck disable=SC2086
        # The ROM identity string must reach the compiler as a quoted literal
        # ("-DGE007_ROMID=\"ntsc-final\""); the region name is the same token the
        # per-region generated versioninfo.h defines.
        if $GCC -fsyntax-only $COMMON $defs "-DGE007_ROMID=\"$name\"" $NET $INC $STD $WARN $SDL_CFLAGS "$f" 2>"$errf"; then
            pass=$((pass + 1))
        else
            fails=$((fails + 1))
            echo "FAIL $name $f"
            if [ -s "$errf" ]; then
                head -12 "$errf"
            else
                echo "  (empty stderr: §D110 harness tell — check that /c/msys64/mingw64/bin is on PATH before blaming the source)"
            fi
        fi
    done
done
rm -f "$errf"
echo "netcheck: $pass PASS / $fails FAIL  (${#files[@]} files x 3 regions)"
[ $fails -eq 0 ] || exit 1
